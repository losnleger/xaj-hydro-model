#include "service.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>

namespace hydro {
std::vector<double> run_core(const Dataset &data, size_t begin, size_t end,
    const std::vector<double> &parameters, double area, const std::vector<double> &initial,
    std::vector<double> &final_state, bool native_hourly) {
    require(begin < end, "EMPTY_PERIOD", "Simulation period must contain daily records");
    std::vector<double> outputs((end - begin) * GH_XAJ_OUTPUT_COUNT);
    final_state.resize(GH_XAJ_STATE_COUNT);
    char error[512]{};
    require(!native_hourly || data.step_seconds == 3600, "MODEL_TIME_STEP_MISMATCH", "Native hourly core requires hourly forcing");
    auto core = data.step_seconds == 3600 ? (native_hourly ? gh_xaj_hourly_native : gh_xaj_hourly) : gh_xaj_daily;
    auto status = core(end - begin, parameters.size(), parameters.data(), area,
        data.values.at("precip_mm").data() + begin, data.values.at("pet_mm").data() + begin,
        initial.size(), initial.data(), final_state.data(), outputs.size(), outputs.data(), error, sizeof(error));
    require(status == GH_OK, "MODEL_NUMERICAL_FAILURE", error);
    return outputs;
}

size_t boundary(const Dataset &data, int64_t time) {
    if (time == data.times.back() + data.step_seconds) return data.times.size();
    auto found = std::lower_bound(data.times.begin(), data.times.end(), time);
    require(found != data.times.end() && *found == time, "TIME_COVERAGE", "Requested boundary is absent from daily axis: " + format_time(time));
    return static_cast<size_t>(found - data.times.begin());
}

static Json score(const Dataset &data, const std::vector<double> &outputs, size_t run_begin, size_t begin, size_t end) {
    require(end - begin >= 2, "INSUFFICIENT_OBSERVATIONS", "At least two daily pairs required");
    std::vector<double> observed, simulated;
    for (size_t index = begin; index < end; ++index) {
        double value = data.values.at("inflow_cms")[index];
        require(std::isfinite(value) && value >= 0, "OBSERVATION_COVERAGE", "All evaluation inflow values must be finite and nonnegative", "dataset.inflow_cms");
        observed.push_back(value);
        simulated.push_back(outputs[(index - run_begin) * GH_XAJ_OUTPUT_COUNT]);
    }
    return metric_values(observed, simulated);
}

struct CalibrationContext {
    const Dataset *data;
    size_t begin;
    size_t train_begin;
    size_t train_end;
    double area;
    const std::vector<double> *initial;
    std::vector<double> observed;
    std::vector<double> simulated;
    std::vector<double> outputs;
    std::array<double, GH_XAJ_STATE_COUNT> final_state{};
};

static double objective(int32_t dimensions, const double *parameters, void *opaque) noexcept {
    try {
        auto &context = *static_cast<CalibrationContext *>(opaque);
        char error[512]{};
        int32_t status = gh_xaj_daily(context.train_end - context.begin, dimensions, parameters, context.area,
            context.data->values.at("precip_mm").data() + context.begin,
            context.data->values.at("pet_mm").data() + context.begin,
            context.initial->size(), context.initial->data(), context.final_state.data(),
            context.outputs.size(), context.outputs.data(), error, sizeof(error));
        if (status != GH_OK) return std::numeric_limits<double>::infinity();
        for (size_t index = context.train_begin; index < context.train_end; ++index)
            context.simulated[index - context.train_begin] = context.outputs[(index - context.begin) * GH_XAJ_OUTPUT_COUNT];
        double metrics[GH_METRIC_COUNT];
        int32_t valid = 0;
        status = gh_metrics(context.observed.size(), context.observed.data(), context.simulated.data(), metrics, &valid, error, sizeof(error));
        if (status != GH_OK || !(valid & (1 << GH_NSE))) return std::numeric_limits<double>::infinity();
        return 1 - metrics[GH_NSE];
    } catch (...) { return std::numeric_limits<double>::infinity(); }
}

Json load_curve(const Json &configuration, const fs::path &root) {
    auto reservoir = configuration.at("reservoir");
    auto path = safe_path(root, reservoir.at("curve_path").get<std::string>());
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "CURVE_NOT_FOUND", "Reservoir curve not found", "reservoir", 404);
    std::ostringstream bytes;
    bytes << input.rdbuf();
    auto rows = parse_csv(bytes.str());
    require(rows.size() >= 3 && rows.front().size() == 3 && rows.front()[0] == "water_level_m" &&
        rows.front()[1] == "storage_m3" && rows.front()[2] == "area_m2", "INVALID_CURVE", "Expected standardized H-V-A curve");
    std::vector<double> levels, volumes, areas;
    for (size_t index = 1; index < rows.size(); ++index) {
        require(rows[index].size() == 3, "INVALID_CURVE", "Invalid curve row");
        std::vector<double> values;
        for (const auto &cell : rows[index]) {
            size_t consumed = 0;
            double value = 0;
            try { value = std::stod(cell, &consumed); }
            catch (...) { throw Failure(422, "INVALID_CURVE", "Curve cells must be finite numbers in m, m3 and m2"); }
            require(consumed == cell.size() && std::isfinite(value), "INVALID_CURVE", "Curve cells must be finite numbers without unit suffixes");
            values.push_back(value);
        }
        require(values[1] >= 0 && values[2] >= 0, "INVALID_CURVE", "Storage and surface area must be nonnegative, in m3 and m2");
        levels.push_back(values[0]);
        volumes.push_back(values[1]);
        areas.push_back(values[2]);
    }
    double lookup = 0;
    char error[512]{};
    auto status = gh_curve_lookup(levels.size(), levels.data(), volumes.data(), levels.front(), &lookup, error, sizeof(error));
    require(status == GH_OK, "INVALID_CURVE", error);
    reservoir["levels_m"] = levels;
    reservoir["storage_m3"] = volumes;
    reservoir["area_m2"] = areas;
    reservoir["curve_sha256"] = digest(bytes.str());
    return reservoir;
}

Workflow::Workflow(fs::path data_root, const fs::path &config_path) : root(fs::weakly_canonical(data_root)), configuration(read_json(config_path)) {
    require(fs::is_directory(root), "INVALID_CONFIGURATION", "data_root must exist");
    require(configuration.at("schema_version") == "0.1" && configuration.at("model_variant") == "xaj_daily_3source_linear_v1" &&
        configuration.at("time-step") == "d" && configuration.at("time_step_seconds") == day_seconds,
        "INVALID_CONFIGURATION", "Expected schema 0.1, xaj_daily_3source_linear_v1 and daily 86400-second step");
    check_id(configuration.at("basin_id"), "basin_id");
    require(configuration.at("state_names") == Json({"WU","WL","WD","F","FR","XS","XI","XG"}),
        "INVALID_CONFIGURATION", "State order mismatch");
    require(configuration.at("parameter_names").get<std::vector<std::string>>() == parameter_names,
        "INVALID_CONFIGURATION", "Parameter order mismatch");
    for (const auto &field : {"initial_parameters","lower","upper"})
        require(configuration.at(field).size() == GH_XAJ_PARAMETER_COUNT, "INVALID_CONFIGURATION", "Expected 14 parameters");
    require(configuration.at("initial_state").size() == GH_XAJ_STATE_COUNT, "INVALID_CONFIGURATION", "Expected 8 initial states");
    auto lower = configuration.at("lower").get<std::vector<double>>();
    auto upper = configuration.at("upper").get<std::vector<double>>();
    auto initial = configuration.at("initial_parameters").get<std::vector<double>>();
    auto state = configuration.at("initial_state").get<std::vector<double>>();
    for (size_t index = 0; index < lower.size(); ++index)
        require(std::isfinite(lower[index]) && std::isfinite(upper[index]) && lower[index] <= initial[index] &&
            initial[index] <= upper[index], "INVALID_CONFIGURATION", "Invalid search box or initial parameters");
    require(lower[9] + lower[10] > 0 && upper[9] + upper[10] < 1, "INVALID_CONFIGURATION", "KI/KG search box violates coupled constraint");
    auto pet_method = configuration.at("pet_method").get<std::string>();
    require(pet_method == "provided_only" || pet_method == "provided_or_oudin", "INVALID_CONFIGURATION", "Unknown pet_method");
    require(configuration.at("calendar_utc_offset_minutes").is_number_integer(), "INVALID_CONFIGURATION", "Calendar offset must be integer minutes");
    int offset = configuration.at("calendar_utc_offset_minutes");
    require(offset >= -720 && offset <= 840, "INVALID_CONFIGURATION", "Calendar offset must be -720..840 minutes");
    if (pet_method == "provided_or_oudin") {
        double latitude = configuration.at("latitude_deg"), latent_heat = configuration.at("latent_heat_mj_kg");
        require(std::isfinite(latitude) && std::abs(latitude) <= 55 && std::isfinite(latent_heat) && latent_heat > 0,
            "INVALID_CONFIGURATION", "Oudin adaptation requires latitude within +/-55 degrees and latent heat >0 MJ/kg");
    }
    const auto &table = configuration.at("forcing_table");
    require(table.is_object() && table.value("time_column", Json()).is_string() && table.value("value_columns", Json()).is_object(),
        "INVALID_CONFIGURATION", "forcing_table requires time_column and value_columns");
    for (const auto &alias : table.at("value_columns").items())
        require(alias.value().is_string() && !alias.value().get<std::string>().empty(), "INVALID_CONFIGURATION", "Table aliases must be nonempty strings");
    if (table.contains("date_only_calendar")) {
        require(table.at("date_only_calendar") == "calendar_day", "INVALID_CONFIGURATION", "Date-only support requires explicit calendar_day");
        auto timezone = table.at("date_only_timezone").get<std::string>();
        require(!timezone.empty() && parse_time("2000-01-01T00:00:00" + timezone) == parse_time("2000-01-01T00:00:00Z") - offset * 60,
            "INVALID_CONFIGURATION", "Date-only timezone must match configured local calendar offset");
    }
    const auto &optimizer = configuration.at("calibration");
    for (const auto &field : {"population_size","max_evaluations","seed"})
        require(optimizer.at(field).is_number_integer(), "INVALID_CONFIGURATION", "DE counts and seed must be integers");
    int64_t population = optimizer.at("population_size"), budget = optimizer.at("max_evaluations"), seed = optimizer.at("seed");
    double mutation = optimizer.at("mutation_factor"), crossover = optimizer.at("crossover_probability");
    require(population >= 4 && population <= 10000 && budget >= population && budget <= 100000000 && seed >= 1 && seed <= 2147483646 &&
        std::isfinite(mutation) && mutation > 0 && mutation <= 2 && std::isfinite(crossover) && crossover >= 0 && crossover <= 1,
        "INVALID_CONFIGURATION", "Invalid DE population, budget, seed, mutation or crossover configuration");
    const auto &reservoir = configuration.at("reservoir");
    check_id(reservoir.at("config_id"), "reservoir.config_id");
    double design_level = reservoir.at("design_flood_level_m"), other_net = reservoir.at("other_net_volume_m3_per_step");
    require(std::isfinite(design_level) && std::isfinite(other_net) && !reservoir.at("water_level_datum").get<std::string>().empty() &&
        !reservoir.at("other_net_basis").get<std::string>().empty(), "INVALID_CONFIGURATION", "Reservoir datum, design level and explicit net-water basis are required");
    require(configuration.at("warnings").is_array() && configuration.at("validation_scope").is_string(),
        "INVALID_CONFIGURATION", "warnings and validation_scope are required audit metadata");
    Dataset zero;
    zero.values["precip_mm"] = {0}; zero.values["pet_mm"] = {0};
    std::vector<double> final_state;
    run_core(zero, 0, 1, lower, configuration.at("area_km2"), state, final_state);
    run_core(zero, 0, 1, upper, configuration.at("area_km2"), state, final_state);
    run_core(zero, 0, 1, initial, configuration.at("area_km2"), state, final_state);
    load_curve(configuration, root);
}

fs::path output_path(const fs::path &root, const Json &save, const std::string &field,
    const fs::path &fallback, const std::string &run_id) {
    fs::path requested = fallback;
    if (save.contains(field) && !save.at(field).is_null()) requested = save.at(field).get<std::string>();
    auto path = safe_path(root, requested);
    if (path.extension() != ".csv") path /= run_id + ".csv";
    require(!fs::exists(path), "OUTPUT_EXISTS", "Output already exists", field, 409);
    return path;
}

Json reservoir_run(const Dataset &data, const std::vector<double> &outputs, size_t run_begin,
    size_t begin, size_t end, const Json &reservoir, double initial_level, const fs::path &output_path_value) {
    require(data.values.count("outflow_cms"), "OUTFLOW_REQUIRED", "Water level calculation requires outflow_cms", "dataset.outflow_cms");
    auto levels = reservoir.at("levels_m").get<std::vector<double>>();
    auto volumes = reservoir.at("storage_m3").get<std::vector<double>>();
    double initial_storage;
    char error[512]{};
    auto status = gh_curve_lookup(levels.size(), levels.data(), volumes.data(), initial_level, &initial_storage, error, sizeof(error));
    require(status == GH_OK, "STORAGE_OUT_OF_RANGE", error, "reservoir.initial_water_level_m");
    double level = initial_level, storage = initial_storage, maximum_residual = 0;
    double other_net = reservoir.at("other_net_volume_m3_per_step");
    std::ostringstream csv;
    Json level_series = Json::array();
    csv << std::setprecision(17) << "time_end,water_level_m,storage_m3,outflow_cms,water_balance_residual_m3\n";
    for (size_t index = begin; index < end; ++index) {
        double result[4];
        auto inflow = outputs[(index - run_begin) * GH_XAJ_OUTPUT_COUNT];
        double outflow = data.values.at("outflow_cms")[index];
        status = gh_reservoir_step(levels.size(), levels.data(), volumes.data(), level, inflow, outflow,
            other_net, data.step_seconds, result, error, sizeof(error));
        require(status == GH_OK, "STORAGE_OUT_OF_RANGE", "Reservoir step " + format_time(data.times[index]) + ": " + error, "reservoir");
        level = result[1]; storage = result[2];
        level_series.push_back(level);
        maximum_residual = std::max(maximum_residual, std::abs(result[3]));
        csv << format_time(data.times[index] + data.step_seconds) << ',' << level << ',' << storage << ',' << outflow << ',' << result[3] << '\n';
    }
    return {{"csv",csv.str()},{"path",output_path_value.string()},{"water_level_m",level_series},
        {"initial_time",format_time(data.times[begin])},{"initial_water_level_m",initial_level},{"initial_storage_m3",initial_storage},
        {"final_water_level_m",level},{"final_storage_m3",storage},{"maximum_balance_residual_m3",maximum_residual},
        {"other_net_volume_m3_per_step",other_net},{"other_net_basis",reservoir.at("other_net_basis")},
        {"water_level_datum",reservoir.at("water_level_datum")},{"design_flood_level_m",reservoir.at("design_flood_level_m")},
        {"curve_sha256",reservoir.at("curve_sha256")},{"release_mode","provided"},{"professional_validation","observation_accuracy_not_assessed"}};
}

Json response_series(const Dataset &data, const std::vector<double> &outputs, size_t run_begin,
    size_t begin, size_t end, const Json &reservoir_result) {
    Json series = {{"time",Json::array()},{"time_end",Json::array()},{"inflow_cms",Json::array()},
        {"water_level_m",reservoir_result.is_null() ? Json(nullptr) : reservoir_result.at("water_level_m")}};
    for (size_t index = begin; index < end; ++index) {
        series["time"].push_back(format_time(data.times[index]));
        series["time_end"].push_back(format_time(data.times[index] + data.step_seconds));
        series["inflow_cms"].push_back(outputs[(index - run_begin) * GH_XAJ_OUTPUT_COUNT]);
    }
    return series;
}

bool compatible_implementation(const Json &model) {
    auto implementation = model.value("implementation_sha256", "");
    return model.at("core_abi") == gh_abi_version() && compatible_hourly_implementation(implementation);
}

bool compatible_hourly_implementation(const std::string &implementation) {
    return implementation == HYDRO_IMPLEMENTATION_SHA256 ||
        (std::string(HYDRO_COMPATIBLE_PUBLIC_V010_SHA256).size() == 64 && implementation == HYDRO_COMPATIBLE_PUBLIC_V010_SHA256);
}

Json model_table_configuration(const Json &model) {
    const auto &config = model.at("configuration");
    return config.at("forcing_table");
}

static Json model_acceptance(const fs::path &root, const std::string &model_id, const Json &model) {
    auto path = safe_path(root, fs::path("outputs/acceptance") / (model_id + ".json"));
    if (!fs::exists(path)) return nullptr;
    auto record = read_json(path);
    require(record.at("model_id") == model_id && record.at("model_sha256") == digest(model.dump()),
        "ACCEPTANCE_MODEL_MISMATCH", "Acceptance record does not match this immutable model package", "model_id", 409);
    require(record.at("professional_acceptance") == "passed" && record.at("basis") == "owner_confirmation" &&
        record.at("scope").is_string() && record.at("warnings").is_array(),
        "INVALID_ACCEPTANCE_RECORD", "Acceptance requires explicit owner basis, scope and remaining limitations", "model_id", 409);
    record["record_path"] = path.string();
    return record;
}

std::string inflow_csv(const Dataset &data, const std::vector<double> &outputs, size_t run_begin, size_t begin, size_t end) {
    std::ostringstream csv;
    csv << std::setprecision(17) << "time,time_end,inflow_cms,inflow_volume_m3,total_balance_residual_mm\n";
    for (size_t index = begin; index < end; ++index) {
        auto offset = (index - run_begin) * GH_XAJ_OUTPUT_COUNT;
        auto flow = outputs[offset];
        csv << format_time(data.times[index]) << ',' << format_time(data.times[index] + data.step_seconds) << ',' << flow << ','
            << flow * data.step_seconds << ',' << outputs[offset + 9] << '\n';
    }
    return csv.str();
}

Json state_package(const std::string &model_id, const Json &model, int64_t time,
    const std::vector<double> &state, const Json &reservoir_result) {
    Json package = {{"schema_version","0.1"},{"model_id",model_id},{"model_sha256",digest(model.dump())},
        {"time-step","d"},{"time",format_time(time)},{"state_names",{"WU","WL","WD","F","FR","XS","XI","XG"}},
        {"catchment_state",state},{"curve_sha256",model.at("reservoir").at("curve_sha256")}};
    package["reservoir_water_level_m"] = reservoir_result.is_null() ? Json(nullptr) : reservoir_result.at("final_water_level_m");
    return package;
}

Json Workflow::train(const Json &request, const std::string &run_id) {
    if (request.value("time-step", "") == "h") return train_hourly(request, run_id);
    require(request.at("time-step").get<std::string>() == "d", "MODEL_TIME_STEP_MISMATCH", "Only the daily core is available", "time-step");
    require(request.at("warmup").is_boolean(), "INVALID_FIELD", "warmup must be boolean", "warmup", 400);
    bool warmup = request.at("warmup");
    int64_t train_start = parse_time(request.at("train-start-time"));
    int64_t train_end = parse_time(request.at("train-end-time"));
    require(train_end > train_start, "TRAIN_PERIOD_CONFLICT", "Training end must follow start");
    bool validation = request.contains("val-start-time") || request.contains("val-end-time");
    require(!validation || (request.contains("val-start-time") && request.contains("val-end-time")),
        "VALIDATION_PERIOD_CONFLICT", "Validation start/end must appear together");
    int64_t val_start = validation ? parse_time(request.at("val-start-time")) : train_end;
    int64_t val_end = validation ? parse_time(request.at("val-end-time")) : train_end;
    require(!validation || (val_start >= train_end && val_end > val_start), "VALIDATION_PERIOD_CONFLICT", "Validation must follow training without overlap");
    int64_t run_start = train_start;
    if (!warmup) {
        for (const auto &field : {"warmup-start-time","warmup-time","warmup-end-time"})
            require(!request.contains(field), "WARMUP_CONFLICT", "warmup=false conflicts with warmup time fields", field);
    } else {
        require(request.contains("warmup-start-time") || request.contains("warmup-time"), "WARMUP_CONFLICT", "Supply warmup-start-time or warmup-time");
        if (request.contains("warmup-time")) {
            require(request.at("warmup-time").is_number_integer(), "WARMUP_CONFLICT", "warmup-time must be integer steps");
            int64_t steps = request.at("warmup-time");
            require(steps > 0 && steps <= 20000, "WARMUP_CONFLICT", "warmup-time must be 1..20000 daily steps");
            run_start = train_start - steps * day_seconds;
        }
        if (request.contains("warmup-start-time")) {
            int64_t explicit_start = parse_time(request.at("warmup-start-time"));
            require(!request.contains("warmup-time") || explicit_start == run_start, "WARMUP_CONFLICT", "Warmup fields disagree");
            run_start = explicit_start;
        }
        require(run_start < train_start, "WARMUP_CONFLICT", "Warmup must start before training");
        require(!request.contains("warmup-end-time") || parse_time(request.at("warmup-end-time")) == train_start,
            "WARMUP_CONFLICT", "Warmup end must equal training start");
    }
    std::string model_id = request.at("save_model").at("id");
    check_id(model_id, "save_model.id");
    auto registry = safe_path(root, fs::path("outputs/model_registry") / (model_id + ".json"));
    require(!fs::exists(registry), "MODEL_EXISTS", "Model ID already exists", "save_model.id", 409);
    fs::path model_directory = fs::path("outputs/models") / model_id;
    if (request.at("save_model").contains("path") && !request.at("save_model").at("path").is_null())
        model_directory = request.at("save_model").at("path").get<std::string>();
    model_directory = safe_path(root, model_directory);
    require(!fs::exists(model_directory), "MODEL_EXISTS", "Model directory already exists", "save_model.path", 409);
    Json config = configuration;
    auto lower = config.at("lower").get<std::vector<double>>();
    auto upper = config.at("upper").get<std::vector<double>>();
    auto initial_parameters = config.at("initial_parameters").get<std::vector<double>>();
    if (request.contains("base_model_id")) {
        std::string base_id = request.at("base_model_id");
        check_id(base_id, "base_model_id");
        auto location = read_json(safe_path(root, fs::path("outputs/model_registry") / (base_id + ".json")));
        auto base = read_json(safe_path(root, location.at("model_path").get<std::string>()));
        require(digest(base.dump()) == location.at("model_sha256"), "MODEL_HASH_MISMATCH", "Base model package has changed", "base_model_id", 409);
        require(compatible_implementation(base),
            "MODEL_VERSION_MISMATCH", "Base model belongs to a different implementation; explicit migration required", "base_model_id", 409);
        require(base.at("time-step") == "d" && base.at("model_variant") == "xaj_daily_3source_linear_v1", "MODEL_TIME_STEP_MISMATCH", "Base model incompatible");
        config = base.at("configuration");
        config["forcing_table"] = model_table_configuration(base);
        lower = config.at("lower").get<std::vector<double>>(); upper = config.at("upper").get<std::vector<double>>();
        initial_parameters = base.at("parameters").get<std::vector<double>>();
        if (request.contains("tune_parameters")) {
            auto tune = request.at("tune_parameters").get<std::vector<std::string>>();
            std::set<std::string> selected(tune.begin(), tune.end());
            require(!selected.empty() && selected.size() == tune.size(), "INVALID_TUNE_PARAMETERS", "Tune list must be nonempty and unique");
            for (const auto &name : selected)
                require(std::find(parameter_names.begin(), parameter_names.end(), name) != parameter_names.end(), "INVALID_TUNE_PARAMETERS", "Unknown parameter: " + name);
            for (size_t index = 0; index < parameter_names.size(); ++index)
                if (!selected.count(parameter_names[index])) lower[index] = upper[index] = initial_parameters[index];
        }
    } else require(!request.contains("tune_parameters"), "BASE_MODEL_REQUIRED", "tune_parameters requires base_model_id");
    auto data = load_dataset(request.at("dataset"), true, root, config.at("forcing_table"));
    std::string pet_source;
    prepare_pet(data, config, pet_source);
    size_t begin = boundary(data, run_start), train_begin = boundary(data, train_start), training_end = boundary(data, train_end);
    size_t validation_begin = boundary(data, val_start), end = boundary(data, val_end);
    require(training_end - train_begin >= 2 && (!validation || end - validation_begin >= 2), "INSUFFICIENT_OBSERVATIONS", "Evaluation periods require at least two observations");
    auto state = config.at("initial_state").get<std::vector<double>>();
    CalibrationContext context{&data,begin,train_begin,training_end,config.at("area_km2"),&state,{},{},{},{}};
    for (size_t index = train_begin; index < training_end; ++index) {
        double observation = data.values.at("inflow_cms")[index];
        require(std::isfinite(observation) && observation >= 0, "OBSERVATION_COVERAGE", "Training needs complete nonnegative inflow observations", "dataset.inflow_cms");
        context.observed.push_back(observation);
    }
    require(!metric_values(context.observed, context.observed).at("NSE").is_null(), "UNDEFINED_OBJECTIVE", "Training observations must have nonzero variance");
    if (validation) {
        for (size_t index = validation_begin; index < end; ++index)
            require(std::isfinite(data.values.at("inflow_cms")[index]) && data.values.at("inflow_cms")[index] >= 0,
                "OBSERVATION_COVERAGE", "Validation needs complete nonnegative inflow observations", "dataset.inflow_cms");
    }
    context.simulated.resize(context.observed.size());
    context.outputs.resize((training_end - begin) * GH_XAJ_OUTPUT_COUNT);
    const auto &optimizer = config.at("calibration");
    gh_de_options options{GH_XAJ_PARAMETER_COUNT, optimizer.at("population_size"), optimizer.at("max_evaluations"),
        optimizer.at("seed"), optimizer.at("mutation_factor"), optimizer.at("crossover_probability")};
    gh_de_result result{};
    std::vector<double> parameters(GH_XAJ_PARAMETER_COUNT);
    char error[512]{};
    auto status = gh_de_minimize(&options, lower.data(), upper.data(), initial_parameters.data(), objective, &context,
        parameters.data(), &result, error, sizeof(error));
    require(status == GH_OK && std::isfinite(result.best_cost), "CALIBRATION_FAILED", error);
    std::vector<double> final_state;
    auto outputs = run_core(data, begin, end, parameters, config.at("area_km2"), state, final_state);
    Json metrics = {{"train",score(data,outputs,begin,train_begin,training_end)},
        {"val",validation ? score(data,outputs,begin,validation_begin,end) : Json(nullptr)}};
    auto reservoir = load_curve(config, root);
    Json reservoir_result = nullptr;
    if (request.contains("reservoir")) {
        const auto &settings = request.at("reservoir");
        require(settings.value("config_id", reservoir.at("config_id").get<std::string>()) == reservoir.at("config_id"), "RESERVOIR_CONFIG_MISMATCH", "Unknown reservoir config_id", "reservoir.config_id", 404);
        require(settings.value("release_mode", "provided") == "provided", "INVALID_RELEASE_MODE", "Only provided release is supported");
        require(settings.contains("initial_water_level_m"), "INITIAL_STATE_REQUIRED", "Supply reservoir initial level at training start");
        reservoir_result = reservoir_run(data,outputs,begin,train_begin,end,reservoir,settings.at("initial_water_level_m"),model_directory / "water_level.csv");
    }
    Json package = {{"api_schema_version","0.1"},{"model_id",model_id},{"model_variant","xaj_daily_3source_linear_v1"},
        {"core_abi",gh_abi_version()},{"time-step","d"},{"parameter_names",parameter_names},{"parameters",parameters},
        {"implementation_sha256",HYDRO_IMPLEMENTATION_SHA256},{"numerical_sha256",HYDRO_NUMERICAL_SHA256},{"compiler",HYDRO_COMPILER_VERSION},
        {"configuration",config},{"initial_state",state},{"warmup_steps",train_begin-begin},{"reservoir",reservoir},
        {"pet_source",pet_source},{"validation_scope",config.at("validation_scope")},{"professional_acceptance","pending"},
        {"status","trained_unvalidated"},{"validation_executed",validation},{"metrics",metrics},
        {"optimizer",{{"method","DE/rand/1/bin"},{"configuration",optimizer},{"evaluations",result.evaluations},
            {"completed_generations",result.completed_generations},{"final_seed",result.final_seed},{"stop_reason","evaluation_budget"},
            {"best_cost",result.best_cost},{"convergence_claimed",false},{"effective_lower",lower},{"effective_upper",upper}}},
        {"training_period",{format_time(train_start),format_time(train_end)}},{"validation_period",validation ? Json::array({format_time(val_start),format_time(val_end)}) : Json(nullptr)},
        {"sources",data.sources},{"request_sha256",digest(request.dump())},{"warnings",config.at("warnings")}};
    package["aligned_dataset_sha256"] = digest(dataset_snapshot(data).dump());
    if (request.contains("base_model_id")) package["base_model_id"] = request.at("base_model_id");
    std::string state_id = run_id + "_state";
    Json state_value = state_package(model_id,package,val_end,final_state,reservoir_result);
    Json response = {{"run_id",run_id},{"model_id",model_id},{"time-step","d"},{"status","trained_unvalidated"},
        {"validation_scope",config.at("validation_scope")},{"professional_acceptance","pending"},{"validation_executed",validation},
        {"pet_source",pet_source},{"metrics",metrics},{"reservoir_validation",reservoir_result.is_null() ? "not_run" : "development_replay_only"},
        {"model_path",(model_directory / "model.json").string()},{"inflow",(model_directory / "inflow.csv").string()},
        {"water_level",reservoir_result.is_null() ? Json(nullptr) : reservoir_result.at("path")},
        {"state_id",state_id},{"state_time",format_time(val_end)},{"optimizer",package.at("optimizer")},{"warnings",config.at("warnings")},
        {"series",response_series(data,outputs,begin,train_begin,end,reservoir_result)}};
    fs::create_directories(model_directory);
    write_text(model_directory / "inflow.csv",inflow_csv(data,outputs,begin,train_begin,end));
    if (!reservoir_result.is_null()) {
        write_text(model_directory / "water_level.csv",reservoir_result.at("csv"));
        reservoir_result.erase("csv");
        reservoir_result.erase("water_level_m");
        write_json(model_directory / "water_level_metadata.json",reservoir_result);
    }
    write_json(model_directory / "request.json",request);
    archive_dataset(model_directory,data);
    write_json(model_directory / "model.json",package);
    write_json(safe_path(root,fs::path("outputs/states") / (state_id + ".json")),state_value);
    write_json(model_directory / "response.json",response);
    write_json(registry,{{"model_id",model_id},{"model_path",(model_directory / "model.json").string()},{"model_sha256",digest(package.dump())}});
    return response;
}

Json Workflow::simulate(const Json &request, const std::string &run_id) {
    auto requested_step = request.value("time-step", "d");
    if (!request.contains("time-step")) {
        std::string selected_id = request.at("model_id");
        check_id(selected_id, "model_id");
        auto selected = read_json(safe_path(root, fs::path("outputs/model_registry") / (selected_id + ".json")));
        requested_step = read_json(safe_path(root, selected.at("model_path").get<std::string>())).at("time-step");
    }
    if (requested_step == "h") return simulate_hourly(request, run_id);
    require(requested_step == "d", "MODEL_TIME_STEP_MISMATCH", "Supported simulation steps are d and h", "time-step");
    std::string model_id = request.at("model_id");
    check_id(model_id,"model_id");
    auto registry = read_json(safe_path(root,fs::path("outputs/model_registry") / (model_id + ".json")));
    auto model = read_json(safe_path(root,registry.at("model_path").get<std::string>()));
    require(digest(model.dump()) == registry.at("model_sha256"), "MODEL_HASH_MISMATCH", "Model package has changed", "model_id", 409);
    require(compatible_implementation(model),
        "MODEL_VERSION_MISMATCH", "Model belongs to a different implementation; explicit migration required", "model_id", 409);
    require(model.at("time-step") == "d" && model.at("model_variant") == "xaj_daily_3source_linear_v1", "MODEL_TIME_STEP_MISMATCH", "Incompatible model package");
    auto config = model.at("configuration");
    auto data = load_dataset(request.at("dataset"), false, root, model_table_configuration(model));
    std::string pet_source;
    prepare_pet(data,config,pet_source);
    require(pet_source == model.at("pet_source"), "INPUT_SOURCE_INCOMPATIBLE", "PET derivation source differs from trained package", "dataset");
    int64_t start = request.contains("start-time") ? parse_time(request.at("start-time")) : data.times.front();
    int64_t end_time = request.contains("end-time") ? parse_time(request.at("end-time")) : data.times.back() + day_seconds;
    require(start < end_time, "INVALID_PERIOD", "Simulation end must follow start");
    size_t begin = boundary(data,start), end = boundary(data,end_time), run_begin = begin;
    auto initial = model.at("initial_state").get<std::vector<double>>();
    Json settings = request.value("reservoir",Json::object());
    auto reservoir = model.at("reservoir");
    require(settings.value("config_id",reservoir.at("config_id").get<std::string>()) == reservoir.at("config_id"),
        "RESERVOIR_CONFIG_MISMATCH", "Reservoir configuration differs from package", "reservoir.config_id", 409);
    require(settings.value("release_mode","provided") == "provided", "INVALID_RELEASE_MODE", "Only provided release supported");
    Json state = nullptr;
    Json initial_level = settings.value("initial_water_level_m",Json(nullptr));
    if (request.contains("state_id")) {
        std::string state_id = request.at("state_id");
        check_id(state_id,"state_id");
        state = read_json(safe_path(root,fs::path("outputs/states") / (state_id + ".json")));
        require(state.at("model_id") == model_id && state.at("model_sha256") == digest(model.dump()) &&
            state.at("time-step") == "d" && state.at("schema_version") == "0.1" &&
            state.at("curve_sha256") == reservoir.at("curve_sha256"), "STATE_MODEL_MISMATCH", "State is incompatible with model", "state_id", 409);
        require(parse_time(state.at("time")) == start, "STATE_TIME_MISMATCH", "State time must equal simulation start", "state_id", 409);
        initial = state.at("catchment_state").get<std::vector<double>>();
        if (!state.at("reservoir_water_level_m").is_null()) {
            if (!initial_level.is_null()) require(std::abs(initial_level.get<double>() - state.at("reservoir_water_level_m").get<double>()) <= 1e-8,
                "INITIAL_STATE_CONFLICT", "Explicit initial water level conflicts with saved state", "reservoir.initial_water_level_m", 409);
            initial_level = state.at("reservoir_water_level_m");
        }
    } else {
        int64_t warmup_steps = model.at("warmup_steps");
        require(start - data.times.front() >= warmup_steps * day_seconds, "INITIAL_STATE_REQUIRED", "Supply matching state_id or pre-start forcing covering saved warmup policy", "state_id");
        run_begin = boundary(data,start - warmup_steps * day_seconds);
    }
    require(!initial_level.is_null() && initial_level.is_number(), "INITIAL_STATE_REQUIRED", "Water level requires initial_water_level_m or matching reservoir state", "reservoir.initial_water_level_m");
    Json save = request.value("save_path",Json::object());
    auto inflow_path = output_path(root,save,"inflow",fs::path("outputs/sim") / model_id / "inflow",run_id);
    auto level_path = output_path(root,save,"water_level",fs::path("outputs/sim") / model_id / "water_level",run_id);
    require(inflow_path != level_path, "OUTPUT_PATH_CONFLICT", "Inflow and water level paths must differ", "save_path");
    std::vector<double> final_state;
    auto outputs = run_core(data,run_begin,end,model.at("parameters").get<std::vector<double>>(),config.at("area_km2"),initial,final_state);
    auto levels = reservoir_run(data,outputs,run_begin,begin,end,reservoir,initial_level,level_path);
    auto level_csv = levels.at("csv").get<std::string>();
    auto series = response_series(data,outputs,run_begin,begin,end,levels);
    levels.erase("csv");
    levels.erase("water_level_m");
    auto acceptance = model_acceptance(root,model_id,model);
    std::string state_id = run_id + "_state";
    Json response = {{"run_id",run_id},{"model_id",model_id},{"status","completed"},{"time-step","d"},
        {"start-time",format_time(start)},{"end-time",format_time(end_time)},{"initialization_start",format_time(data.times[run_begin])},
        {"pet_source",pet_source},{"state_id",state_id},{"validation_scope",model.at("validation_scope")},
        {"professional_acceptance",acceptance.is_null() ? "pending" : "passed"},{"acceptance",acceptance},
        {"release_mode","provided"},{"inflow",inflow_path.string()},
        {"water_level",level_path.string()},{"series",series},{"water_balance",levels},{"sources",data.sources},
        {"warnings",acceptance.is_null() ? model.at("warnings") : acceptance.at("warnings")}};
    auto metadata_path = safe_path(root,fs::path("outputs/runs") / run_id / "response.json");
    write_text(inflow_path,inflow_csv(data,outputs,run_begin,begin,end));
    write_text(level_path,level_csv);
    write_json(safe_path(root,fs::path("outputs/states") / (state_id + ".json")),state_package(model_id,model,end_time,final_state,levels));
    write_json(metadata_path,response);
    write_json(metadata_path.parent_path() / "request.json",request);
    archive_dataset(metadata_path.parent_path(),data);
    return response;
}

Json Workflow::simulate_hourly(const Json &request, const std::string &run_id) {
    std::string model_id = request.at("model_id");
    check_id(model_id, "model_id");
    auto registry = read_json(safe_path(root, fs::path("outputs/model_registry") / (model_id + ".json")));
    auto model = read_json(safe_path(root, registry.at("model_path").get<std::string>()));
    auto model_hash = digest(model.dump());
    require(model_hash == registry.at("model_sha256"), "MODEL_HASH_MISMATCH", "Parent model package has changed", "model_id", 409);
    require(compatible_implementation(model), "MODEL_VERSION_MISMATCH", "Daily parent requires explicit compatible implementation", "model_id", 409);
    if (model.at("time-step") == "h") return simulate_fitted_hourly(request, run_id, model);
    require(model.at("time-step") == "d" && model.at("model_variant") == "xaj_daily_3source_linear_v1",
        "MODEL_TIME_STEP_MISMATCH", "Hourly adaptation requires the versioned daily parent contract");
    const auto &adaptation = request.at("hourly_adaptation");
    require(adaptation.value("acknowledge_exploratory", false) && adaptation.value("forcing_interval", "") == "start" &&
        adaptation.value("pet_policy", "") == "provided_hourly_pet_scenario", "HOURLY_ASSUMPTIONS_REQUIRED",
        "Hourly simulation requires explicit exploratory, start-interval and provided-PET scenario policies", "hourly_adaptation");
    for (const auto &field : {"forcing_basis", "pet_basis", "initial_level_basis", "outflow_basis", "daily_initialization_basis"})
        require(adaptation.contains(field) && adaptation.at(field).is_string() && !adaptation.at(field).get<std::string>().empty(),
            "HOURLY_ASSUMPTIONS_REQUIRED", "Explicit basis required", std::string("hourly_adaptation.") + field);
    auto config = model.at("configuration");
    auto mapping = model_table_configuration(model);
    auto data = load_dataset(request.at("dataset"), false, root, mapping, 3600);
    std::string pet_source;
    prepare_pet(data, config, pet_source);
    require(pet_source == "provided_pet", "PET_REQUIRED", "Hourly scenario requires complete hourly PET");
    int64_t start = request.contains("start-time") ? parse_time(request.at("start-time")) : data.times.front();
    int64_t end_time = request.contains("end-time") ? parse_time(request.at("end-time")) : data.times.back() + data.step_seconds;
    require(start < end_time, "INVALID_PERIOD", "Simulation end must follow start");
    size_t begin = boundary(data, start), end = boundary(data, end_time);
    auto reservoir = model.at("reservoir");
    const auto &settings = request.at("reservoir");
    require(settings.value("config_id", reservoir.at("config_id").get<std::string>()) == reservoir.at("config_id"),
        "RESERVOIR_CONFIG_MISMATCH", "Reservoir differs from parent model", "reservoir.config_id", 409);
    require(settings.value("release_mode", "provided") == "provided", "INVALID_RELEASE_MODE", "Only provided release supported");
    require(settings.contains("other_net_volume_m3_per_step") && settings.at("other_net_volume_m3_per_step").is_number() &&
        settings.contains("other_net_basis") && settings.at("other_net_basis").is_string() &&
        !settings.at("other_net_basis").get<std::string>().empty(), "HOURLY_ASSUMPTIONS_REQUIRED",
        "Specify other net volume in m3 per hour and its basis", "reservoir");
    double other_net = settings.at("other_net_volume_m3_per_step");
    require(std::isfinite(other_net), "INVALID_FIELD", "Other net volume must be finite");
    reservoir["other_net_volume_m3_per_step"] = other_net;
    reservoir["other_net_basis"] = settings.at("other_net_basis");
    Json initial_level = settings.value("initial_water_level_m", Json(nullptr));
    auto initial = model.at("initial_state").get<std::vector<double>>();
    Json initialization;
    Dataset daily;
    bool replayed_daily = false;
    if (request.contains("state_id")) {
        require(!request.contains("initialization"), "INITIAL_STATE_CONFLICT", "Choose hourly state_id or daily initialization");
        std::string prior_id = request.at("state_id");
        check_id(prior_id, "state_id");
        auto prior = read_json(safe_path(root, fs::path("outputs/states") / (prior_id + ".json")));
        require(prior.at("model_id") == model_id && prior.at("model_sha256") == model_hash && prior.at("time-step") == "h" &&
            prior.at("schema_version") == "0.1" && prior.at("curve_sha256") == reservoir.at("curve_sha256") &&
            compatible_hourly_implementation(prior.at("hourly_implementation_sha256")) &&
            prior.at("adaptation_sha256") == digest(adaptation.dump()) && prior.at("other_net_volume_m3_per_step") == other_net,
            "STATE_MODEL_MISMATCH", "Hourly state contract, forcing policy or reservoir boundary differs", "state_id", 409);
        require(parse_time(prior.at("time")) == start, "STATE_TIME_MISMATCH", "Hourly state time must equal start", "state_id", 409);
        initial = prior.at("catchment_state").get<std::vector<double>>();
        if (!initial_level.is_null()) require(std::abs(initial_level.get<double>() - prior.at("reservoir_water_level_m").get<double>()) <= 1e-8,
            "INITIAL_STATE_CONFLICT", "Explicit level conflicts with saved hourly state", "reservoir.initial_water_level_m", 409);
        initial_level = prior.at("reservoir_water_level_m");
        initialization = {{"kind", "hourly_state"}, {"state_id", prior_id}, {"time", format_time(start)}};
    } else {
        require(request.contains("initialization"), "INITIAL_STATE_REQUIRED", "Provide daily initialization.dataset or compatible hourly state_id");
        daily = load_dataset(request.at("initialization").at("dataset"), false, root, mapping);
        std::string daily_pet_source;
        prepare_pet(daily, config, daily_pet_source);
        require(daily_pet_source == model.at("pet_source"), "INPUT_SOURCE_INCOMPATIBLE", "Daily initialization PET differs from parent model");
        int64_t parent_phase = parse_time(model.at("training_period").at(0));
        require((daily.times.front() - parent_phase) % day_seconds == 0 && (start - parent_phase) % day_seconds == 0,
            "INITIALIZATION_CALENDAR_MISMATCH", "Daily initialization and hourly start must match the parent daily boundary phase", "initialization");
        size_t daily_end = boundary(daily, start);
        require(daily_end >= model.at("warmup_steps").get<size_t>() && daily_end > 0,
            "INITIAL_STATE_REQUIRED", "Daily initialization does not cover parent warmup policy");
        std::vector<double> initialized;
        run_core(daily, 0, daily_end, model.at("parameters").get<std::vector<double>>(), config.at("area_km2"), initial, initialized);
        initial = initialized;
        replayed_daily = true;
        initialization = {{"kind", "daily_replay"}, {"start", format_time(daily.times.front())}, {"end", format_time(start)},
            {"steps", daily_end}, {"pet_source", daily_pet_source}, {"sources", daily.sources}};
    }
    require(initial_level.is_number() && std::isfinite(initial_level.get<double>()), "INITIAL_STATE_REQUIRED", "Supply finite initial reservoir level");
    auto save = request.value("save_path", Json::object());
    auto inflow_path = output_path(root, save, "inflow", fs::path("outputs/sim") / model_id / "hourly/inflow", run_id);
    auto level_path = output_path(root, save, "water_level", fs::path("outputs/sim") / model_id / "hourly/water_level", run_id);
    require(inflow_path != level_path, "OUTPUT_PATH_CONFLICT", "Inflow and water level paths must differ");
    std::vector<double> final_state;
    auto outputs = run_core(data, begin, end, model.at("parameters").get<std::vector<double>>(), config.at("area_km2"), initial, final_state);
    auto levels = reservoir_run(data, outputs, begin, begin, end, reservoir, initial_level, level_path);
    auto series = response_series(data, outputs, begin, begin, end, levels);
    auto level_csv = levels.at("csv").get<std::string>();
    levels.erase("csv"); levels.erase("water_level_m");
    std::string state_id = run_id + "_state";
    auto state = state_package(model_id, model, end_time, final_state, levels);
    state["time-step"] = "h";
    state["hourly_implementation_sha256"] = HYDRO_IMPLEMENTATION_SHA256;
    state["adaptation_sha256"] = digest(adaptation.dump());
    state["other_net_volume_m3_per_step"] = other_net;
    Json warnings = {"Daily calibrated parameters transferred to hourly scale without hourly recalibration or professional acceptance",
        "Provided hourly PET is an explicit cross-source scenario; daily Oudin K has not been recalibrated",
        "Forcing interval, rainfall representation, initial reservoir level and release reconstruction require source confirmation",
        "Daily initialization preserves the parent calculation calendar; source calendars require explicit reconciliation"};
    Json response = {{"run_id", run_id}, {"model_id", model_id}, {"time-step", "h"}, {"time_step_seconds", 3600}, {"status", "completed_exploratory"},
        {"model_variant", "xaj_hourly_daily_parameters_v1"}, {"model_sha256", model_hash}, {"hourly_implementation_sha256", HYDRO_IMPLEMENTATION_SHA256},
        {"daily_numerical_sha256", HYDRO_NUMERICAL_SHA256}, {"compiler", HYDRO_COMPILER_VERSION},
        {"start-time", format_time(start)}, {"end-time", format_time(end_time)}, {"pet_source", "provided_hourly_pet_scenario"},
        {"professional_acceptance", "pending"}, {"validation_scope", "hourly exploratory transfer; observation accuracy not accepted"},
        {"hourly_adaptation", adaptation}, {"initialization", initialization}, {"initial_catchment_state", initial},
        {"state_id", state_id}, {"state_time", format_time(end_time)}, {"inflow", inflow_path.string()}, {"water_level", level_path.string()},
        {"series", series}, {"water_balance", levels}, {"sources", data.sources}, {"warnings", warnings}};
    auto directory = safe_path(root, fs::path("outputs/runs") / run_id);
    write_text(inflow_path, inflow_csv(data, outputs, begin, begin, end));
    write_text(level_path, level_csv);
    write_json(safe_path(root, fs::path("outputs/states") / (state_id + ".json")), state);
    write_json(directory / "request.json", request);
    write_json(directory / "response.json", response);
    archive_dataset(directory, data);
    if (replayed_daily) archive_dataset(directory / "initialization", daily);
    return response;
}

Json Workflow::execute(const std::string &route, const Json &request, const std::string &run_id) {
    require(request.is_object(), "INVALID_JSON", "Top-level JSON must be object", "", 400);
    if (route == "/train-val") return train(request,run_id);
    if (route == "/simulations") {
        if (request.contains("dispatch")) return simulate_dispatch(request,run_id);
        return simulate(request,run_id);
    }
    throw Failure(404,"ROUTE_NOT_FOUND","Unknown business route");
}
}
