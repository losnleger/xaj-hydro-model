#include "service.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <numeric>
#include <set>
#include <sstream>

namespace hydro {
namespace {
constexpr const char *fitted_variant = "xaj_hourly_native_multievent_v1";

struct IntervalObservation {
    size_t begin;
    size_t end;
    double observed;
    double hours;
};

struct HourlyEvent {
    std::string id;
    std::string role;
    Dataset hourly;
    Dataset daily;
    std::vector<IntervalObservation> observations;
    std::string observation_bytes;
    Json observation_source;
    std::string daily_pet_source;
    double mean = 0;
    double variance_sum = 0;
    double duration = 0;
};

struct EventRun {
    std::vector<double> outputs;
    std::vector<double> initial;
    std::vector<double> final_state;
    double daily_residual = 0;
};

std::vector<double> to_daily(const std::vector<double> &hourly) {
    require(hourly.size() == GH_XAJ_PARAMETER_COUNT, "INVALID_PARAMETERS", "Expected 14 native hourly parameters");
    auto daily = hourly;
    double release = hourly[9] + hourly[10];
    require(release > 0 && release < 1, "INVALID_PARAMETERS", "Hourly KI+KG must lie strictly between zero and one");
    double daily_release = -std::expm1(24 * std::log1p(-release));
    require(daily_release > 0 && daily_release < 1, "INVALID_PARAMETERS", "Daily-equivalent release must be representable");
    daily[9] = daily_release * hourly[9] / release;
    daily[10] = daily_release * hourly[10] / release;
    for (size_t index = 11; index < 14; ++index) daily[index] = std::pow(hourly[index], 24);
    return daily;
}

std::vector<double> from_daily(const std::vector<double> &daily) {
    auto hourly = daily;
    double release = daily[9] + daily[10];
    require(release > 0 && release < 1, "INVALID_PARAMETERS", "Daily prior KI+KG outside domain");
    double hourly_release = -std::expm1(std::log1p(-release) / 24);
    hourly[9] = hourly_release * daily[9] / release;
    hourly[10] = hourly_release * daily[10] / release;
    for (size_t index = 11; index < 14; ++index) hourly[index] = std::pow(daily[index], 1.0 / 24);
    return hourly;
}

int64_t policy_phase(const Json &policy) {
    require(policy.at("daily_start_hour_local").is_number_integer() && policy.at("utc_offset_minutes").is_number_integer(),
        "HOURLY_ASSUMPTIONS_REQUIRED", "Save explicit local daily start hour and UTC offset minutes");
    int64_t hour = policy.at("daily_start_hour_local"), offset = policy.at("utc_offset_minutes");
    require(hour >= 0 && hour < 24 && offset >= -720 && offset <= 840,
        "HOURLY_ASSUMPTIONS_REQUIRED", "Invalid local daily start hour or UTC offset");
    return ((hour * 3600 - offset * 60) % day_seconds + day_seconds) % day_seconds;
}

Dataset initialization_data(const Json &request, const Dataset &hourly, const Json &config,
    const fs::path &root, size_t days, std::string &pet_source, const Json &policy) {
    require(request.contains("initialization"), "INITIAL_STATE_REQUIRED", "Provide initialization.dataset ending at the first hourly driver");
    auto daily = load_dataset(request.at("initialization").at("dataset"), false, root, config.at("forcing_table"));
    prepare_pet(daily, config, pet_source);
    require(daily.times.size() == days && daily.times.back() + day_seconds == hourly.times.front(),
        "INITIALIZATION_TIME_MISMATCH", "Daily initialization must contain the saved warmup count and end exactly at the first hourly driver");
    auto phase = policy_phase(policy);
    require(daily.times.front() % day_seconds == phase && hourly.times.front() % day_seconds == phase,
        "INITIALIZATION_CALENDAR_MISMATCH", "Initialization and hourly drivers must start at the saved local daily boundary");
    return daily;
}

EventRun evaluate_event(const HourlyEvent &event, const std::vector<double> &parameters,
    double area, const std::vector<double> &initial) {
    EventRun result;
    auto daily = to_daily(parameters);
    auto initialization_outputs = run_core(event.daily, 0, event.daily.times.size(), daily, area, initial, result.initial);
    for (size_t index = 0; index < event.daily.times.size(); ++index)
        result.daily_residual = std::max(result.daily_residual, std::abs(initialization_outputs[index * GH_XAJ_OUTPUT_COUNT + 9]));
    result.outputs = run_core(event.hourly, 0, event.hourly.times.size(), parameters, area, result.initial, result.final_state, true);
    return result;
}

std::vector<double> interval_flows(const HourlyEvent &event, const std::vector<double> &outputs) {
    std::vector<double> simulated;
    for (const auto &observation : event.observations) {
        double total = 0;
        for (size_t index = observation.begin; index < observation.end; ++index)
            total += outputs[index * GH_XAJ_OUTPUT_COUNT];
        simulated.push_back(total / observation.hours);
    }
    return simulated;
}

Json weighted_score(const HourlyEvent &event, const std::vector<double> &simulated) {
    require(simulated.size() == event.observations.size(), "METRIC_SIZE", "Interval pair count differs");
    double simulated_mean = 0;
    double squared_error = 0, absolute_error = 0, observed_total = 0, simulated_total = 0;
    for (size_t index = 0; index < simulated.size(); ++index) {
        const auto &observation = event.observations[index];
        double difference = simulated[index] - observation.observed;
        simulated_mean += observation.hours * simulated[index] / event.duration;
        squared_error += observation.hours * difference * difference;
        absolute_error += observation.hours * std::abs(difference);
        observed_total += observation.hours * observation.observed;
        simulated_total += observation.hours * simulated[index];
    }
    double simulated_variance = 0, covariance = 0;
    for (size_t index = 0; index < simulated.size(); ++index) {
        const auto &observation = event.observations[index];
        simulated_variance += observation.hours * std::pow(simulated[index] - simulated_mean, 2);
        covariance += observation.hours * (observation.observed - event.mean) * (simulated[index] - simulated_mean);
    }
    Json result = {{"count",simulated.size()},{"duration_hours",event.duration},{"weighting","native_interval_duration_hours"},
        {"NSE",1 - squared_error / event.variance_sum},{"RMSE",std::sqrt(squared_error / event.duration)},
        {"MAE",absolute_error / event.duration},{"observed_volume_m3",observed_total * 3600},
        {"simulated_volume_m3",simulated_total * 3600},{"PBIAS",observed_total > 0 ? Json(100 * (simulated_total - observed_total) / observed_total) : Json(nullptr)},
        {"KGE2009",nullptr},{"r",nullptr},{"alpha",nullptr},{"beta",nullptr}};
    if (simulated_variance > 0 && event.mean > 0) {
        double correlation = covariance / std::sqrt(event.variance_sum * simulated_variance);
        double alpha = std::sqrt(simulated_variance / event.variance_sum);
        double beta = simulated_mean / event.mean;
        result["r"] = correlation; result["alpha"] = alpha; result["beta"] = beta;
        result["KGE2009"] = 1 - std::sqrt(std::pow(correlation - 1, 2) + std::pow(alpha - 1, 2) + std::pow(beta - 1, 2));
    }
    auto peak = std::max_element(event.observations.begin(), event.observations.end(),
        [](const auto &left, const auto &right) { return left.observed < right.observed; });
    auto peak_index = static_cast<size_t>(peak - event.observations.begin());
    auto simulated_peak = std::max_element(simulated.begin(), simulated.end());
    auto simulated_index = static_cast<size_t>(simulated_peak - simulated.begin());
    result["reference_peak"] = {{"mean_cms",peak->observed},{"time",format_time(event.hourly.times[peak->begin])},
        {"time_end",format_time(event.hourly.times.front() + peak->end * 3600)}, {"duration_hours",peak->hours},
        {"simulated_same_interval_cms",simulated[peak_index]}};
    result["simulated_peak_on_observation_intervals"] = {{"mean_cms",*simulated_peak},
        {"time",format_time(event.hourly.times[event.observations[simulated_index].begin])},
        {"duration_hours",event.observations[simulated_index].hours}};
    return result;
}

void load_observations(HourlyEvent &event, const Json &request, const fs::path &root) {
    if (request.contains("observation_intervals")) {
        event.observation_bytes = read_table_csv(root, request.at("observation_intervals"), event.observation_source);
        auto rows = parse_csv(event.observation_bytes);
        require(rows.size() >= 3 && rows.size() <= 20001 && rows.front() == std::vector<std::string>({"time","time_end","inflow_cms"}),
            "INVALID_OBSERVATIONS", "Expected interval CSV time,time_end,inflow_cms with at least two records");
        for (size_t index = 1; index < rows.size(); ++index) {
            require(rows[index].size() == 3, "INVALID_OBSERVATIONS", "Invalid interval CSV row width");
            auto begin = boundary(event.hourly, parse_time(rows[index][0]));
            auto end = boundary(event.hourly, parse_time(rows[index][1]));
            size_t consumed = 0;
            double observed = std::stod(rows[index][2], &consumed);
            require(begin < end && std::isfinite(observed) && observed >= 0 && consumed == rows[index][2].size(),
                "INVALID_OBSERVATIONS", "Interval duration and finite nonnegative inflow are required");
            require(event.observations.empty() || begin >= event.observations.back().end,
                "OBSERVATION_OVERLAP", "Observation intervals must be ordered and nonoverlapping");
            event.observations.push_back({begin,end,observed,static_cast<double>(end - begin)});
        }
    } else {
        require(event.hourly.values.count("inflow_cms"), "INFLOW_REQUIRED", "Provide inflow_cms or observation_intervals");
        const auto &inflow = event.hourly.values.at("inflow_cms");
        for (size_t index = 0; index < inflow.size(); ++index) {
            if (!std::isfinite(inflow[index])) continue;
            require(inflow[index] >= 0, "INVALID_OBSERVATIONS", "Negative observed inflow is not silently clipped");
            event.observations.push_back({index,index + 1,inflow[index],1});
        }
        event.observation_source = {{"kind","hourly_dataset_targets"}};
    }
    require(event.observations.size() >= 2, "INSUFFICIENT_OBSERVATIONS", "Each event needs at least two valid intervals");
    for (const auto &observation : event.observations) {
        event.duration += observation.hours;
        event.mean += observation.hours * observation.observed;
    }
    event.mean /= event.duration;
    for (const auto &observation : event.observations)
        event.variance_sum += observation.hours * std::pow(observation.observed - event.mean, 2);
    require(event.variance_sum > 0, "UNDEFINED_OBJECTIVE", "Event observations must have nonzero variance");
}

struct HourlyObjective {
    std::vector<const HourlyEvent *> training;
    double area;
    std::vector<double> initial;
};

double event_objective(int32_t dimensions, const double *parameters, void *opaque) noexcept {
    try {
        auto &context = *static_cast<HourlyObjective *>(opaque);
        std::vector<double> candidate(parameters, parameters + dimensions);
        double cost = 0;
        for (const auto *event : context.training) {
            auto run = evaluate_event(*event, candidate, context.area, context.initial);
            auto simulated = interval_flows(*event, run.outputs);
            double squared_error = 0;
            for (size_t index = 0; index < simulated.size(); ++index)
                squared_error += event->observations[index].hours * std::pow(simulated[index] - event->observations[index].observed, 2);
            cost += squared_error / event->variance_sum;
        }
        return cost / context.training.size();
    } catch (...) { return std::numeric_limits<double>::infinity(); }
}

Json native_state(const std::string &model_id, const Json &model, int64_t time,
    const std::vector<double> &state, const Json &reservoir) {
    auto result = state_package(model_id, model, time, state, reservoir);
    result["time-step"] = "h";
    result["model_variant"] = fitted_variant;
    result["hourly_implementation_sha256"] = HYDRO_IMPLEMENTATION_SHA256;
    result["input_policy_sha256"] = digest(model.at("input_policy").dump());
    result["other_net_volume_m3_per_step"] = reservoir.is_null() ? model.at("reservoir").at("other_net_volume_m3_per_step") : reservoir.at("other_net_volume_m3_per_step");
    return result;
}
}

Json Workflow::train_hourly(const Json &request, const std::string &run_id) {
    require(request.at("warmup").is_boolean() && request.at("warmup").get<bool>(), "WARMUP_REQUIRED", "Hourly event calibration requires independently replayed warmup");
    require(request.at("warmup-time").is_number_integer(), "WARMUP_CONFLICT", "warmup-time must be integer hours");
    int64_t warmup_hours = request.at("warmup-time");
    require(warmup_hours >= 24 && warmup_hours <= 480000 && warmup_hours % 24 == 0,
        "WARMUP_CONFLICT", "Hourly warmup-time must be 24..480000 hours and divisible by 24");
    require(!request.contains("warmup-start-time") && !request.contains("warmup-end-time"),
        "WARMUP_CONFLICT", "Event-specific daily initialization defines warmup start/end; use warmup-time in hours");
    int64_t train_start = parse_time(request.at("train-start-time")), train_end = parse_time(request.at("train-end-time"));
    bool validation = request.contains("val-start-time") || request.contains("val-end-time");
    require(train_start < train_end && (!validation || (request.contains("val-start-time") && request.contains("val-end-time"))),
        "INVALID_PERIOD", "Provide ordered training and paired validation boundaries");
    int64_t val_start = validation ? parse_time(request.at("val-start-time")) : train_end;
    int64_t val_end = validation ? parse_time(request.at("val-end-time")) : train_end;
    require(!validation || (val_start >= train_end && val_end > val_start), "VALIDATION_PERIOD_CONFLICT", "Validation must follow training without overlap");
    std::string model_id = request.at("save_model").at("id");
    check_id(model_id, "save_model.id");
    auto registry_path = safe_path(root, fs::path("outputs/model_registry") / (model_id + ".json"));
    fs::path directory = safe_path(root, fs::path("outputs/models") / model_id);
    if (request.at("save_model").contains("path") && !request.at("save_model").at("path").is_null())
        directory = safe_path(root, request.at("save_model").at("path").get<std::string>());
    require(!fs::exists(registry_path) && !fs::exists(directory), "MODEL_EXISTS", "Model id or output directory already exists", "save_model", 409);
    std::string base_id = request.at("base_model_id");
    check_id(base_id, "base_model_id");
    auto registry = read_json(safe_path(root, fs::path("outputs/model_registry") / (base_id + ".json")));
    auto base = read_json(safe_path(root, registry.at("model_path").get<std::string>()));
    require(digest(base.dump()) == registry.at("model_sha256"), "MODEL_HASH_MISMATCH", "Base model package changed", "base_model_id", 409);
    require(compatible_implementation(base), "MODEL_VERSION_MISMATCH", "Base model requires explicit implementation compatibility", "base_model_id", 409);
    bool native_base = base.at("time-step") == "h" && base.at("model_variant") == fitted_variant;
    require(native_base || (base.at("time-step") == "d" && base.at("model_variant") == "xaj_daily_3source_linear_v1"),
        "MODEL_TIME_STEP_MISMATCH", "Expected daily prior or fitted native hourly model");
    auto config = base.at("configuration");
    config["forcing_table"] = model_table_configuration(base);
    require(native_base || config.at("basin_id") == configuration.at("basin_id"), "BASIN_CONFIGURATION_MISMATCH", "Hourly search settings must belong to the prior basin");
    auto settings = native_base ? config.at("hourly_calibration") : configuration.at("hourly_calibration");
    require(settings.at("objective") == "mean_event_duration_weighted_1_minus_nse", "INVALID_CONFIGURATION", "Unsupported hourly calibration objective");
    config["hourly_calibration"] = settings;
    config["calibration"] = settings.value("optimizer", config.at("calibration"));
    auto lower = settings.at("lower").get<std::vector<double>>(), upper = settings.at("upper").get<std::vector<double>>();
    auto initial = base.at("parameters").get<std::vector<double>>();
    if (!native_base) initial = from_daily(initial);
    require(lower.size() == 14 && upper.size() == 14 && initial.size() == 14, "INVALID_CONFIGURATION", "Hourly bounds require 14 native hourly parameters");
    auto tune = request.value("tune_parameters", settings.at("tune_parameters").get<std::vector<std::string>>());
    std::set<std::string> selected(tune.begin(), tune.end());
    require(!selected.empty() && selected.size() == tune.size(), "INVALID_TUNE_PARAMETERS", "Tune parameters must be unique and nonempty");
    for (const auto &name : selected)
        require(std::find(parameter_names.begin(), parameter_names.end(), name) != parameter_names.end(), "INVALID_TUNE_PARAMETERS", "Unknown parameter: " + name);
    for (size_t index = 0; index < 14; ++index) {
        require(std::isfinite(lower[index]) && std::isfinite(upper[index]) && lower[index] <= initial[index] && initial[index] <= upper[index],
            "INVALID_CONFIGURATION", "Hourly prior must be within explicit native-hourly bounds: " + parameter_names[index]);
        if (!selected.count(parameter_names[index])) lower[index] = upper[index] = initial[index];
    }
    require(lower[9] + lower[10] > 0 && upper[9] + upper[10] < 0.5, "INVALID_CONFIGURATION", "Hourly release box must preserve a representable daily warmup equivalent");
    Dataset probe; probe.step_seconds = 3600; probe.values["precip_mm"] = {0}; probe.values["pet_mm"] = {0};
    auto zero = config.at("initial_state").get<std::vector<double>>();
    std::vector<double> probe_state;
    for (const auto &parameters : {lower,upper,initial}) {
        to_daily(parameters);
        run_core(probe, 0, 1, parameters, config.at("area_km2"), zero, probe_state, true);
    }
    const auto &policy = request.at("input_policy");
    require(policy.is_object() && policy.at("forcing_interval") == "start" && policy.at("pet_policy").is_string() &&
        !policy.at("pet_policy").get<std::string>().empty() && policy.at("basis").is_string() && !policy.at("basis").get<std::string>().empty(),
        "HOURLY_ASSUMPTIONS_REQUIRED", "Input policy requires start intervals, PET policy and explicit basis");
    require(!native_base || policy == base.at("input_policy"), "INPUT_SOURCE_INCOMPATIBLE", "Fine tuning must retain the native base input policy");
    const auto &descriptions = request.at("events");
    require(descriptions.is_array() && !descriptions.empty() && descriptions.size() <= 100, "INVALID_EVENTS", "Provide 1..100 separate flood events");
    std::set<std::string> ids;
    std::vector<HourlyEvent> events;
    bool has_train = false, has_val = false;
    for (const auto &description : descriptions) {
        HourlyEvent event;
        event.id = description.at("id"); event.role = description.at("role");
        check_id(event.id, "events.id");
        require(ids.insert(event.id).second && (event.role == "train" || (validation && event.role == "val")),
            "INVALID_EVENTS", "Event ids must be unique and roles must match declared train/validation periods");
        event.hourly = load_dataset(description.at("dataset"), false, root, config.at("forcing_table"), 3600);
        std::string pet_source;
        prepare_pet(event.hourly, config, pet_source);
        require(pet_source == "provided_pet", "PET_REQUIRED", "Hourly events require complete provided hourly PET");
        event.daily = initialization_data(description, event.hourly, config, root, warmup_hours / 24, event.daily_pet_source, policy);
        require(events.empty() || event.daily_pet_source == events.front().daily_pet_source,
            "INPUT_SOURCE_INCOMPATIBLE", "All events must share the same daily initialization PET source");
        load_observations(event, description, root);
        int64_t first = event.hourly.times.front() + event.observations.front().begin * 3600;
        int64_t last = event.hourly.times.front() + event.observations.back().end * 3600;
        require(first >= (event.role == "train" ? train_start : val_start) && last <= (event.role == "train" ? train_end : val_end),
            "EVENT_PERIOD_CONFLICT", "Observation intervals fall outside their role's declared period");
        for (const auto &previous : events)
            require(event.hourly.times.front() >= previous.hourly.times.back() + 3600 || previous.hourly.times.front() >= event.hourly.times.back() + 3600,
                "EVENT_OVERLAP", "Flood driver windows cannot overlap or be duplicated across roles");
        has_train |= event.role == "train"; has_val |= event.role == "val";
        events.push_back(std::move(event));
    }
    require(has_train && (!validation || has_val), "INVALID_EVENTS", "Declared periods must contain corresponding flood events");
    HourlyObjective context{{},config.at("area_km2"),zero};
    for (const auto &event : events) if (event.role == "train") context.training.push_back(&event);
    const auto &optimizer = config.at("calibration");
    int64_t population = optimizer.at("population_size"), budget = optimizer.at("max_evaluations"), seed = optimizer.at("seed");
    require(population >= 4 && population <= 10000 && budget >= population && budget <= 100000000 && seed >= 1 && seed <= 2147483646,
        "INVALID_CONFIGURATION", "Invalid hourly DE population, budget or seed");
    gh_de_options options{14,static_cast<int32_t>(population),static_cast<int32_t>(budget),static_cast<int32_t>(seed),
        optimizer.at("mutation_factor"),optimizer.at("crossover_probability")};
    gh_de_result optimized{};
    std::vector<double> parameters(14);
    char error[512]{};
    auto status = gh_de_minimize(&options, lower.data(), upper.data(), initial.data(), event_objective, &context,
        parameters.data(), &optimized, error, sizeof(error));
    require(status == GH_OK && std::isfinite(optimized.best_cost), "CALIBRATION_FAILED", error);
    auto reservoir = load_curve(config, root);
    const auto &net = request.at("reservoir");
    double other_net = net.at("other_net_volume_m3_per_step");
    require(std::isfinite(other_net) && net.at("other_net_basis").is_string() && !net.at("other_net_basis").get<std::string>().empty(),
        "HOURLY_ASSUMPTIONS_REQUIRED", "Save explicit other net exchange in m3 per hour");
    reservoir["other_net_volume_m3_per_step"] = other_net; reservoir["other_net_basis"] = net.at("other_net_basis");
    Json metrics = {{"train",{{"event_count",0},{"mean_event_NSE",0.0}}},{"val",{{"event_count",0},{"mean_event_NSE",0.0}}}};
    Json outcomes = Json::array(), archives = Json::array();
    Json series = {{"event_id",Json::array()},{"role",Json::array()},{"time",Json::array()},{"time_end",Json::array()},
        {"inflow_cms",Json::array()},{"water_level_m",nullptr}};
    std::vector<EventRun> runs;
    std::ostringstream csv;
    csv << std::setprecision(17) << "event_id,role,time,time_end,inflow_cms,inflow_volume_m3,total_balance_residual_mm\n";
    for (const auto &event : events) {
        auto run = evaluate_event(event, parameters, context.area, zero);
        auto baseline = evaluate_event(event, initial, context.area, zero);
        auto scores = weighted_score(event, interval_flows(event, run.outputs));
        auto baseline_scores = weighted_score(event, interval_flows(event, baseline.outputs));
        int count = metrics[event.role]["event_count"];
        double mean_nse = metrics[event.role]["mean_event_NSE"];
        metrics[event.role]["event_count"] = count + 1;
        metrics[event.role]["mean_event_NSE"] = mean_nse + scores.at("NSE").get<double>();
        double maximum = 0;
        for (size_t index = 0; index < event.hourly.times.size(); ++index) {
            double flow = run.outputs[index * 10];
            maximum = std::max(maximum,std::abs(run.outputs[index * 10 + 9]));
            auto time = format_time(event.hourly.times[index]), time_end = format_time(event.hourly.times[index] + 3600);
            series["event_id"].push_back(event.id); series["role"].push_back(event.role);
            series["time"].push_back(time); series["time_end"].push_back(time_end); series["inflow_cms"].push_back(flow);
            csv << event.id << ',' << event.role << ',' << time << ',' << time_end << ',' << flow << ',' << flow * 3600 << ',' << run.outputs[index * 10 + 9] << '\n';
        }
        outcomes.push_back({{"id",event.id},{"role",event.role},{"metrics",scores},{"prior_metrics",baseline_scores},
            {"initial_catchment_state",run.initial},{"final_catchment_state",run.final_state},
            {"maximum_hourly_balance_residual_mm",maximum},{"maximum_warmup_balance_residual_mm",run.daily_residual},
            {"start-time",format_time(event.hourly.times.front())},{"end-time",format_time(event.hourly.times.back() + 3600)},
            {"sources",event.hourly.sources},{"initialization_sources",event.daily.sources},{"observation_source",event.observation_source}});
        archives.push_back({{"id",event.id},{"role",event.role},{"hourly_dataset_sha256",digest(dataset_snapshot(event.hourly).dump())},
            {"daily_dataset_sha256",digest(dataset_snapshot(event.daily).dump())},{"observation_source",event.observation_source}});
        runs.push_back(std::move(run));
    }
    for (const auto &role : {"train","val"}) {
        int count = metrics[role]["event_count"];
        metrics[role]["mean_event_NSE"] = count ? Json(metrics[role]["mean_event_NSE"].get<double>() / count) : Json(nullptr);
    }
    require(std::abs(1 - metrics["train"]["mean_event_NSE"].get<double>() - optimized.best_cost) < 1e-10,
        "CALIBRATION_OBJECTIVE_MISMATCH", "Saved training objective differs from independent final evaluation");
    Json warnings = {"Hourly target discharge provenance and independence must be assessed for each dataset",
        "Rainfall/PET representation and initial state policies require independent review",
        "Only event windows are fitted; continuous real-time forecasting and professional acceptance remain pending"};
    Json package = {{"api_schema_version","0.1"},{"model_id",model_id},{"model_variant",fitted_variant},{"time-step","h"},
        {"time_step_seconds",3600},{"parameter_semantics","native_hourly"},{"core_abi",gh_abi_version()},
        {"implementation_sha256",HYDRO_IMPLEMENTATION_SHA256},{"numerical_sha256",HYDRO_NUMERICAL_SHA256},{"compiler",HYDRO_COMPILER_VERSION},
        {"configuration",config},{"parameter_names",parameter_names},{"parameters",parameters},{"initial_state",zero},
        {"warmup_steps",warmup_hours},{"warmup_daily_steps",warmup_hours / 24},{"initialization_pet_source",events.front().daily_pet_source},
        {"reservoir",reservoir},{"pet_source","provided_pet"},{"input_policy",policy},{"base_model_id",base_id},{"base_model_sha256",digest(base.dump())},
        {"training_period",{format_time(train_start),format_time(train_end)}},
        {"validation_period",validation ? Json::array({format_time(val_start),format_time(val_end)}) : Json(nullptr)},
        {"status","trained_unvalidated"},{"professional_acceptance","pending"},{"validation_executed",has_val},
        {"validation_scope","multievent_historical_hourly_reconstruction"},{"metrics",metrics},{"events",outcomes},{"sources",archives},
        {"request_sha256",digest(request.dump())},{"warnings",warnings},
        {"optimizer",{{"method","DE/rand/1/bin"},{"configuration",optimizer},{"objective",settings.at("objective")},
            {"training_event_ids",Json::array()},{"validation_used_in_objective",false},{"effective_lower",lower},{"effective_upper",upper},
            {"evaluations",optimized.evaluations},{"completed_generations",optimized.completed_generations},{"final_seed",optimized.final_seed},
            {"stop_reason","evaluation_budget"},{"best_cost",optimized.best_cost},{"convergence_claimed",false}}}};
    for (const auto *event : context.training) package["optimizer"]["training_event_ids"].push_back(event->id);
    Json states = Json::object();
    for (size_t index = 0; index < events.size(); ++index) {
        const auto &event = events[index];
        auto event_directory = directory / "events" / event.id;
        archive_dataset(event_directory, event.hourly); archive_dataset(event_directory / "initialization", event.daily);
        if (!event.observation_bytes.empty()) write_text(event_directory / "observation_intervals.csv",event.observation_bytes);
        write_text(event_directory / "inflow.csv",inflow_csv(event.hourly,runs[index].outputs,0,0,event.hourly.times.size()));
        std::string state_id = run_id + "_" + event.id + "_state";
        states[event.id] = state_id;
        write_json(safe_path(root,fs::path("outputs/states") / (state_id + ".json")),
            native_state(model_id,package,event.hourly.times.back() + 3600,runs[index].final_state,nullptr));
    }
    Json response = {{"run_id",run_id},{"model_id",model_id},{"time-step","h"},{"model_variant",fitted_variant},
        {"parameter_semantics","native_hourly"},{"status","trained_unvalidated"},{"professional_acceptance","pending"},
        {"validation_executed",has_val},{"metrics",metrics},{"events",outcomes},{"optimizer",package.at("optimizer")},
        {"model_path",(directory / "model.json").string()},{"inflow",(directory / "inflow.csv").string()},{"water_level",nullptr},
        {"series",series},{"state_ids",states},{"input_policy",policy},{"warnings",warnings}};
    write_text(directory / "inflow.csv",csv.str()); write_json(directory / "model.json",package);
    write_json(directory / "request.json",request); write_json(directory / "response.json",response);
    write_json(registry_path,{{"model_id",model_id},{"model_path",(directory / "model.json").string()},{"model_sha256",digest(package.dump())}});
    return response;
}

Json Workflow::simulate_fitted_hourly(const Json &request, const std::string &run_id, const Json &model) {
    require(model.at("model_variant") == fitted_variant && model.at("parameter_semantics") == "native_hourly" &&
        compatible_hourly_implementation(model.at("implementation_sha256")), "MODEL_VERSION_MISMATCH", "Fitted hourly model implementation differs", "model_id", 409);
    std::string model_id = model.at("model_id");
    auto config = model.at("configuration");
    auto data = load_dataset(request.at("dataset"),false,root,model_table_configuration(model),3600);
    std::string pet_source;
    prepare_pet(data,config,pet_source);
    require(pet_source == "provided_pet", "PET_REQUIRED", "Fitted hourly model requires complete hourly PET");
    int64_t start = request.contains("start-time") ? parse_time(request.at("start-time")) : data.times.front();
    int64_t end_time = request.contains("end-time") ? parse_time(request.at("end-time")) : data.times.back() + 3600;
    require(start < end_time, "INVALID_PERIOD", "Simulation end must follow start");
    size_t begin = boundary(data,start), end = boundary(data,end_time), run_begin = 0;
    auto reservoir = model.at("reservoir");
    auto settings = request.value("reservoir",Json::object());
    require(settings.value("config_id",reservoir.at("config_id").get<std::string>()) == reservoir.at("config_id") &&
        settings.value("release_mode","provided") == "provided", "RESERVOIR_CONFIG_MISMATCH", "Reservoir or release mode differs");
    if (settings.contains("other_net_volume_m3_per_step")) {
        double other_net = settings.at("other_net_volume_m3_per_step");
        require(std::isfinite(other_net) && settings.contains("other_net_basis") && settings.at("other_net_basis").is_string() &&
            !settings.at("other_net_basis").get<std::string>().empty(), "HOURLY_ASSUMPTIONS_REQUIRED", "Explicit hourly other-net basis required");
        reservoir["other_net_volume_m3_per_step"] = other_net; reservoir["other_net_basis"] = settings.at("other_net_basis");
    }
    Json initial_level = settings.value("initial_water_level_m",Json(nullptr));
    auto initial = model.at("initial_state").get<std::vector<double>>();
    Json initialization;
    Dataset daily;
    if (request.contains("state_id")) {
        require(!request.contains("initialization"), "INITIAL_STATE_CONFLICT", "Choose saved state or initialization dataset");
        std::string state_id = request.at("state_id"); check_id(state_id,"state_id");
        auto state = read_json(safe_path(root,fs::path("outputs/states") / (state_id + ".json")));
        require(state.at("model_id") == model_id && state.at("model_sha256") == digest(model.dump()) && state.at("time-step") == "h" &&
            state.at("model_variant") == fitted_variant && compatible_hourly_implementation(state.at("hourly_implementation_sha256")) &&
            state.at("curve_sha256") == reservoir.at("curve_sha256") && state.at("input_policy_sha256") == digest(model.at("input_policy").dump()) &&
            state.at("other_net_volume_m3_per_step") == reservoir.at("other_net_volume_m3_per_step"),
            "STATE_MODEL_MISMATCH", "State model, implementation, curve or input policy differs", "state_id", 409);
        require(parse_time(state.at("time")) == start, "STATE_TIME_MISMATCH", "State time must equal simulation start", "state_id", 409);
        initial = state.at("catchment_state").get<std::vector<double>>();
        if (!state.at("reservoir_water_level_m").is_null()) {
            if (!initial_level.is_null()) require(std::abs(initial_level.get<double>() - state.at("reservoir_water_level_m").get<double>()) <= 1e-8,
                "INITIAL_STATE_CONFLICT", "Explicit reservoir level differs from saved state", "reservoir.initial_water_level_m", 409);
            initial_level = state.at("reservoir_water_level_m");
        }
        run_begin = begin;
        initialization = {{"kind","native_hourly_state"},{"state_id",state_id},{"time",format_time(start)}};
    } else {
        std::string initialization_pet;
        daily = initialization_data(request,data,config,root,model.at("warmup_daily_steps"),initialization_pet,model.at("input_policy"));
        require(initialization_pet == model.at("initialization_pet_source"), "INPUT_SOURCE_INCOMPATIBLE", "Daily initialization PET differs from trained policy");
        auto equivalent = to_daily(model.at("parameters").get<std::vector<double>>());
        std::vector<double> warmed;
        run_core(daily,0,daily.times.size(),equivalent,config.at("area_km2"),initial,warmed);
        initial = warmed;
        initialization = {{"kind","candidate_daily_equivalent_then_native_hourly"},{"daily_steps",daily.times.size()},
            {"hourly_driver_start",format_time(data.times.front())},{"sources",daily.sources}};
    }
    require(initial_level.is_number() && std::isfinite(initial_level.get<double>()), "INITIAL_STATE_REQUIRED", "Provide initial reservoir level at simulation start");
    auto save = request.value("save_path",Json::object());
    auto inflow_path = output_path(root,save,"inflow",fs::path("outputs/sim") / model_id / "inflow",run_id);
    auto level_path = output_path(root,save,"water_level",fs::path("outputs/sim") / model_id / "water_level",run_id);
    require(inflow_path != level_path, "OUTPUT_PATH_CONFLICT", "Inflow and water level output paths must differ");
    std::vector<double> final_state;
    auto outputs = run_core(data,run_begin,end,model.at("parameters").get<std::vector<double>>(),config.at("area_km2"),initial,final_state,true);
    auto levels = reservoir_run(data,outputs,run_begin,begin,end,reservoir,initial_level,level_path);
    auto series = response_series(data,outputs,run_begin,begin,end,levels);
    auto level_csv = levels.at("csv").get<std::string>(); levels.erase("csv"); levels.erase("water_level_m");
    levels["path"] = level_path.string();
    std::string state_id = run_id + "_state";
    Json response = {{"run_id",run_id},{"model_id",model_id},{"time-step","h"},{"time_step_seconds",3600},
        {"model_variant",fitted_variant},{"parameter_semantics","native_hourly"},{"status","completed"},{"professional_acceptance","pending"},
        {"start-time",format_time(start)},{"end-time",format_time(end_time)},{"hourly_implementation_sha256",HYDRO_IMPLEMENTATION_SHA256},
        {"compiler",HYDRO_COMPILER_VERSION},{"input_policy",model.at("input_policy")},{"initialization",initialization},
        {"initial_catchment_state",initial},{"inflow",inflow_path.string()},{"water_level",level_path.string()},
        {"series",series},{"water_balance",levels},{"state_id",state_id},{"state_time",format_time(end_time)},
        {"sources",data.sources},{"warnings",model.at("warnings")}};
    auto directory = safe_path(root,fs::path("outputs/runs") / run_id);
    write_text(inflow_path,inflow_csv(data,outputs,run_begin,begin,end)); write_text(level_path,level_csv);
    write_json(safe_path(root,fs::path("outputs/states") / (state_id + ".json")),native_state(model_id,model,end_time,final_state,levels));
    write_json(directory / "request.json",request); write_json(directory / "response.json",response);
    archive_dataset(directory,data); if (!daily.times.empty()) archive_dataset(directory / "initialization",daily);
    return response;
}
}
