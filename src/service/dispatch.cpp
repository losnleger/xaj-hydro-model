#include "service.hpp"
#include "hydro_dispatch.h"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>

namespace hydro {
namespace {
void fields(const Json &object, const std::string &path, const std::set<std::string> &allowed,
    const std::set<std::string> &required) {
    require(object.is_object(),"INVALID_DISPATCH_FIELD","Object required",path);
    for (auto entry = object.begin(); entry != object.end(); ++entry)
        require(allowed.count(entry.key()),"UNKNOWN_DISPATCH_FIELD","Unsupported field",path+"."+entry.key());
    for (const auto &key : required)
        require(object.contains(key),"MISSING_DISPATCH_FIELD","Required field missing",path+"."+key);
}

void text_fields(const Json &object, const std::string &path, const std::vector<std::string> &keys) {
    for (const auto &key : keys) require(object.at(key).is_string(),"INVALID_DISPATCH_FIELD","String required",path+"."+key);
}

double number(const Json &object, const std::string &key, const std::string &path = "") {
    auto field = path.empty() ? key : path+"."+key;
    require(object.contains(key) && object.at(key).is_number(),"INVALID_DISPATCH_FIELD","Finite number required",field);
    double value = object.at(key);
    require(std::isfinite(value),"INVALID_DISPATCH_FIELD","Finite number required",field);
    return value;
}

double cell_number(const std::string &cell) {
    size_t consumed = 0;
    double value = 0;
    try { value = std::stod(cell,&consumed); }
    catch (...) { throw Failure(422,"INVALID_TABLE_NUMBER","Finite numeric cell required","reservoir"); }
    require(consumed == cell.size() && std::isfinite(value),"INVALID_TABLE_NUMBER","Malformed numeric cell","reservoir");
    return value;
}

struct Inputs {
    fs::path root;
    Json sources = Json::array();
    std::map<std::string,std::string> bytes;
    std::map<std::string,std::vector<std::vector<std::string>>> cache;
    std::vector<std::vector<std::string>> table(const std::string &location, const std::vector<std::string> &header) {
        if (!cache.count(location)) {
            Json source;
            std::string content;
            auto rows = read_static_table(root,location,source,content);
            sources.push_back(source);
            bytes.emplace(digest(content),content);
            cache.emplace(location,std::move(rows));
        }
        auto rows = cache.at(location);
        if (header.front() == "time" && !rows.empty() && !rows.front().empty() && rows.front().front() == "datetime")
            rows.front().front() = "time";
        require(rows.size() >= 2 && rows.size() <= 1000001 && rows.front() == header,
            "INVALID_STATIC_TABLE","Unexpected header or table size: " + location,"reservoir");
        for (const auto &row : rows) require(row.size() == header.size(),"INVALID_STATIC_TABLE","Row width differs from header","reservoir");
        return rows;
    }
};

struct Gate {
    std::string id;
    double minimum, maximum;
};

struct Relation {
    std::string id;
    int64_t mask;
    int32_t mode;
    std::vector<double> levels, openings, flows;
    gh_discharge_table view() const {
        return {levels.size(),openings.size(),levels.data(),openings.data(),flows.data()};
    }
};

struct Reservoir {
    Json identity;
    std::vector<double> levels, volumes;
    std::vector<Gate> gates;
    std::vector<Relation> relations;
    std::vector<int64_t> masks;
    std::vector<int32_t> modes;
    std::array<double,4> limits;
    double net;
};

size_t gate_index(const std::vector<Gate> &gates, const std::string &id) {
    for (size_t index = 0; index < gates.size(); ++index) if (gates[index].id == id) return index;
    throw Failure(422,"UNKNOWN_GATE","Unknown gate: " + id,"reservoir.gates");
}

Reservoir load_reservoir(const Json &settings, Inputs &inputs) {
    Reservoir result;
    require(settings.is_object() && !settings.contains("release_mode"),"RELEASE_SOURCE_CONFLICT",
        "dispatch cannot be combined with release_mode","reservoir.release_mode");
    fields(settings,"reservoir",{"config_id","initial_water_level_m","water_level_datum","curve_path","design_flood_level_m",
        "other_outflow_cms","other_net_volume_m3_per_step","other_net_basis","gates","discharge_relations","discharge_matching","limits"},
        {"config_id","water_level_datum","curve_path","design_flood_level_m","other_outflow_cms","other_net_volume_m3_per_step",
        "other_net_basis","gates","discharge_relations","discharge_matching","limits"});
    text_fields(settings,"reservoir",{"config_id","water_level_datum","curve_path","other_net_basis"});
    check_id(settings.at("config_id"),"reservoir.config_id");
    require(settings.at("water_level_datum").is_string() && !settings.at("water_level_datum").get<std::string>().empty(),
        "DATUM_REQUIRED","Explicit common water-level datum required","reservoir.water_level_datum");
    number(settings,"design_flood_level_m","reservoir");
    result.net = number(settings,"other_net_volume_m3_per_step","reservoir");
    require(settings.at("other_net_basis").is_string() && !settings.at("other_net_basis").get<std::string>().empty(),
        "NET_VOLUME_BASIS_REQUIRED","Other net volume requires a basis","reservoir.other_net_basis");
    auto curve = inputs.table(settings.at("curve_path"),{"water_level_m","storage_m3","area_m2"});
    Json canonical_curve = Json::array();
    for (size_t row = 1; row < curve.size(); ++row) {
        double level = cell_number(curve[row][0]), volume = cell_number(curve[row][1]), area = cell_number(curve[row][2]);
        require(volume >= 0 && area >= 0 && (result.levels.empty() ||
            (level > result.levels.back() && volume > result.volumes.back())),"INVALID_CURVE","H and S must increase; S/A nonnegative","reservoir.curve_path");
        result.levels.push_back(level); result.volumes.push_back(volume);
        canonical_curve.push_back({level,volume,area});
    }
    require(result.levels.size() >= 2,"INVALID_CURVE","At least two curve nodes required");
    const auto &gates = settings.at("gates");
    require(gates.is_array() && !gates.empty() && gates.size() <= 32,"INVALID_GATES","Require 1..32 gates");
    std::set<std::string> identifiers;
    for (const auto &gate : gates) {
        auto path = "reservoir.gates["+std::to_string(result.gates.size())+"]";
        fields(gate,path,{"id","width_m","height_m","sill_elevation_m","min_opening_m","max_opening_m"},
            {"id","width_m","height_m","sill_elevation_m","min_opening_m","max_opening_m"});
        text_fields(gate,path,{"id"});
        std::string id = gate.at("id"); check_id(id,"gate.id");
        require(identifiers.insert(id).second,"DUPLICATE_GATE","Gate IDs must be unique");
        double width = number(gate,"width_m",path), height = number(gate,"height_m",path);
        number(gate,"sill_elevation_m",path);
        double minimum = number(gate,"min_opening_m",path), maximum = number(gate,"max_opening_m",path);
        require(width > 0 && height > 0 && minimum >= 0 && maximum > 0 && maximum >= minimum && maximum <= height,
            "INVALID_GATE_DIMENSIONS","Invalid dimensions/opening bounds",id);
        result.gates.push_back({id,minimum,maximum});
    }
    const auto &matching = settings.at("discharge_matching");
    fields(matching,"reservoir.discharge_matching",{"mode","allow_single_gate_sum","out_of_range"},{"mode","allow_single_gate_sum","out_of_range"});
    require(matching.at("mode") == "auto" && matching.at("allow_single_gate_sum") == false &&
        matching.at("out_of_range") == "error","UNSUPPORTED_MATCHING","Only auto matching without summation/extrapolation is supported");
    const auto &relations = settings.at("discharge_relations");
    require(relations.is_array() && !relations.empty() && relations.size() <= 256,"INVALID_RELATIONS","Require 1..256 relations");
    identifiers.clear();
    Json canonical_relations = Json::array();
    for (const auto &entry : relations) {
        auto path = "reservoir.discharge_relations["+std::to_string(result.relations.size())+"]";
        fields(entry,path,{"id","gate_ids","opening_mode","hydraulic_condition","path"},
            {"id","gate_ids","opening_mode","hydraulic_condition","path"});
        text_fields(entry,path,{"id","opening_mode","hydraulic_condition","path"});
        require(entry.at("gate_ids").is_array(),"INVALID_DISPATCH_FIELD","Array required",path+".gate_ids");
        for (const auto &id : entry.at("gate_ids")) require(id.is_string(),"INVALID_DISPATCH_FIELD","Gate ID string required",path+".gate_ids");
        Relation relation;
        relation.id = entry.at("id"); check_id(relation.id,"relation.id");
        require(identifiers.insert(relation.id).second,"DUPLICATE_RELATION","Relation IDs must be unique");
        require(entry.at("hydraulic_condition") == "free_outflow","UNSUPPORTED_HYDRAULIC_CONDITION",
            "Only documented free-outflow relations are supported",relation.id);
        relation.mask = 0;
        auto ids = entry.at("gate_ids").get<std::vector<std::string>>();
        require(!ids.empty(),"INVALID_RELATION_GATES","Relation gate set cannot be empty");
        for (const auto &id : ids) {
            auto bit = int64_t(1) << gate_index(result.gates,id);
            require((relation.mask & bit) == 0,"INVALID_RELATION_GATES","Duplicate relation gate");
            relation.mask |= bit;
        }
        std::string mode = entry.at("opening_mode");
        require((mode == "single" && ids.size() == 1) || (mode == "equal" && ids.size() >= 2),
            "INVALID_OPENING_MODE","single needs one gate; equal needs multiple gates");
        relation.mode = mode == "single" ? 1 : 2;
        for (const auto &prior : result.relations) require(prior.mask != relation.mask,
            "AMBIGUOUS_RELATION","Multiple relations apply to the same gate combination");
        auto rows = inputs.table(entry.at("path"),{"water_level_m","gate_opening_m","outflow_cms"});
        std::map<std::pair<double,double>,double> nodes;
        for (size_t row = 1; row < rows.size(); ++row) {
            double level = cell_number(rows[row][0]), opening = cell_number(rows[row][1]);
            require(opening >= 0,"INVALID_RELATION","Negative opening");
            double flow = std::numeric_limits<double>::quiet_NaN();
            if (!rows[row][2].empty() && rows[row][2] != "/" && rows[row][2] != "null") {
                flow = cell_number(rows[row][2]);
                require(flow >= 0,"INVALID_RELATION","Negative discharge");
            }
            require(nodes.emplace(std::make_pair(level,opening),flow).second,"DUPLICATE_RELATION_NODE","Duplicate H/e node");
            relation.levels.push_back(level); relation.openings.push_back(opening);
        }
        auto unique = [](std::vector<double> &values) {
            std::sort(values.begin(),values.end()); values.erase(std::unique(values.begin(),values.end()),values.end());
        };
        unique(relation.levels); unique(relation.openings);
        require(relation.levels.size() >= 2 && relation.openings.size() >= 2 &&
            relation.levels.size()*relation.openings.size() <= 1000000,"INVALID_RELATION","Require bounded two-dimensional H/e table");
        Json canonical_nodes = Json::array();
        for (double opening : relation.openings) {
            double previous = -1;
            for (double level : relation.levels) {
                auto found = nodes.find({level,opening});
                double flow = found == nodes.end() ? std::numeric_limits<double>::quiet_NaN() : found->second;
                if (std::isfinite(flow)) {
                    require(flow >= previous,"NONMONOTONE_RELATION","Q must not decrease with H; verify source",relation.id);
                    previous = flow;
                }
                relation.flows.push_back(flow);
                canonical_nodes.push_back({level,opening,std::isfinite(flow) ? Json(flow) : Json(nullptr)});
            }
        }
        for (size_t level = 0; level < relation.levels.size(); ++level) {
            double previous = -1;
            for (size_t opening = 0; opening < relation.openings.size(); ++opening) {
                double flow = relation.flows[opening*relation.levels.size()+level];
                if (!std::isfinite(flow)) continue;
                require(flow >= previous,"NONMONOTONE_RELATION","Q must not decrease with opening; verify source",relation.id);
                previous = flow;
            }
        }
        Json identity = entry;
        identity.erase("path"); identity["nodes_sha256"] = digest(canonical_nodes.dump());
        canonical_relations.push_back(identity);
        result.masks.push_back(relation.mask); result.modes.push_back(relation.mode);
        result.relations.push_back(std::move(relation));
    }
    const auto &limits = settings.at("limits");
    fields(limits,"reservoir.limits",{"min_water_level_m","max_water_level_m","min_outflow_cms","max_outflow_cms","on_violation"},
        {"min_water_level_m","max_water_level_m","min_outflow_cms","max_outflow_cms","on_violation"});
    require(limits.at("on_violation") == "error","INVALID_LIMITS","Only explicit error on limit violation is supported");
    result.limits = {number(limits,"min_water_level_m","reservoir.limits"),number(limits,"max_water_level_m","reservoir.limits"),
        number(limits,"min_outflow_cms","reservoir.limits"),number(limits,"max_outflow_cms","reservoir.limits")};
    require(result.limits[0] <= result.limits[1] && result.limits[2] >= 0 && result.limits[2] <= result.limits[3],
        "INVALID_LIMITS","Invalid water level/outflow limits");
    result.identity = settings;
    result.identity.erase("initial_water_level_m"); result.identity.erase("other_outflow_cms"); result.identity.erase("curve_path");
    result.identity["curve_sha256"] = digest(canonical_curve.dump());
    result.identity["discharge_relations"] = canonical_relations;
    return result;
}

std::vector<double> time_values(const Json &value, const std::string &field, const Dataset &data,
    size_t begin, size_t end, Inputs &inputs, const std::string &path) {
    std::vector<double> values;
    if (value.is_number()) values.assign(end-begin,value.get<double>());
    else if (value.is_array()) {
        for (size_t index = 0; index < value.size(); ++index) {
            require(value[index].is_number(),"INVALID_DISPATCH_FIELD","Numeric array member required",path+"["+std::to_string(index)+"]");
            values.push_back(value[index].get<double>());
        }
        require(values.size() == end-begin,"TIME_AXIS_MISMATCH","Array must cover the simulation window",field);
    } else {
        require(value.is_string(),"INVALID_DISPATCH_FIELD","Expected number, array or table path/URL",field);
        auto rows = inputs.table(value.get<std::string>(),{"time",field});
        require(rows.size()-1 == end-begin,"TIME_AXIS_MISMATCH","Control table must cover simulation window",field);
        for (size_t index = 0; index < end-begin; ++index) {
            require(parse_time(rows[index+1][0]) == data.times[begin+index],"TIME_AXIS_MISMATCH","Control time differs",field);
            values.push_back(cell_number(rows[index+1][1]));
        }
    }
    for (double current : values) require(std::isfinite(current) && current >= 0,
        "INVALID_DISPATCH_FIELD","Control/outflow values must be finite and nonnegative",path);
    return values;
}

std::vector<double> action_openings(const Json &action, const Reservoir &reservoir) {
    require(action.is_object() && action.size() == 1 && action.contains("gate_opening_m"),
        "INVALID_ACTION","Action must contain exactly one of gate_opening_m or target_outflow_cms");
    const auto &input = action.at("gate_opening_m");
    require(input.is_object() && input.size() == reservoir.gates.size(),"GATE_COVERAGE","Specify all gates");
    std::vector<double> values;
    for (const auto &gate : reservoir.gates) values.push_back(number(input,gate.id));
    return values;
}

int32_t select_relation(const Reservoir &reservoir, const std::vector<double> &openings) {
    for (size_t index = 0; index < openings.size(); ++index) {
        const auto &gate = reservoir.gates[index];
        require(std::isfinite(openings[index]) && openings[index] >= 0 && (openings[index] == 0 ||
            (openings[index] >= gate.minimum && openings[index] <= gate.maximum)),"OPENING_OUT_OF_RANGE","Opening outside gate limits",gate.id);
    }
    int32_t selected = -1;
    char error[512]{};
    auto status = gh_dispatch_select(openings.size(),openings.data(),reservoir.relations.size(),
        reservoir.masks.data(),reservoir.modes.data(),&selected,error,sizeof(error));
    require(status == GH_OK,"RELATION_NOT_MATCHED",error,"reservoir.discharge_relations");
    return selected;
}

void validate_action(const Json &action, const Reservoir &reservoir) {
    if (action.contains("target_outflow_cms")) {
        require(action.size() == 1 && number(action,"target_outflow_cms") >= 0,"INVALID_ACTION","Invalid target action");
    } else select_relation(reservoir,action_openings(action,reservoir));
}

bool conditions(const Json &when, double level, double inflow) {
    require(when.is_object() && !when.empty(),"INVALID_RULE","Nonempty when object required");
    std::vector<double> actual, thresholds;
    std::vector<int32_t> comparators;
    const std::map<std::string,int32_t> codes = {{"gt",1},{"gte",2},{"lt",3},{"lte",4}};
    for (auto variable = when.begin(); variable != when.end(); ++variable) {
        require(variable.key() == "water_level_m" || variable.key() == "inflow_cms","INVALID_RULE","Unsupported condition variable");
        require(variable.value().is_object() && !variable.value().empty(),"INVALID_RULE","Condition comparisons required");
        for (auto comparison = variable.value().begin(); comparison != variable.value().end(); ++comparison) {
            require(codes.count(comparison.key()),"INVALID_RULE","Unsupported comparator");
            actual.push_back(variable.key() == "water_level_m" ? level : inflow);
            thresholds.push_back(number(variable.value(),comparison.key())); comparators.push_back(codes.at(comparison.key()));
        }
    }
    int32_t matches = 0;
    char error[512]{};
    require(gh_dispatch_conditions(actual.size(),actual.data(),thresholds.data(),comparators.data(),&matches,error,sizeof(error)) == GH_OK,
        "INVALID_RULE",error);
    return matches != 0;
}

void commit_run(const fs::path &root, const std::string &run_id, const std::map<fs::path,std::string> &outputs,
    const Json &request, const Json &response, const Json &state, const Dataset &data, const Dataset &daily, const Inputs &inputs) {
    auto final_directory = safe_path(root,fs::path("outputs/runs")/run_id);
    auto staging = safe_path(root,fs::path("outputs/runs")/("."+run_id+"_staging"));
    require(!fs::exists(final_directory) && !fs::exists(staging),"OUTPUT_EXISTS","Run already exists","run_id",409);
    for (const auto &entry : outputs) {
        require(!fs::exists(entry.first),"OUTPUT_EXISTS","Output already exists",entry.first.string(),409);
        fs::create_directories(entry.first.parent_path());
    }
    fs::create_directories(staging);
    write_json(staging/"request.json",request); write_json(staging/"response.json",response);
    write_json(staging/"effective_reservoir.json",response.at("effective_reservoir"));
    archive_dataset(staging,data);
    if (!daily.times.empty()) archive_dataset(staging/"initialization",daily);
    for (const auto &entry : inputs.bytes) write_text(staging/"reservoir_inputs"/(entry.first+".bin"),entry.second);
    size_t index = 0;
    std::vector<std::pair<fs::path,fs::path>> pending;
    for (const auto &entry : outputs) {
        require(!fs::exists(entry.first),"OUTPUT_EXISTS","Output already exists",entry.first.string(),409);
        auto temporary = staging/("output_"+std::to_string(index++)+".csv");
        write_text(temporary,entry.second); pending.push_back({temporary,entry.first});
    }
    write_json(staging/"state.json",state);
    fs::rename(staging,final_directory);
    for (const auto &entry : pending) {
        fs::create_directories(entry.second.parent_path());
        fs::rename(final_directory/entry.first.filename(),entry.second);
    }
    auto state_path = safe_path(root,fs::path("outputs/states")/(response.at("state_id").get<std::string>()+".json"));
    require(!fs::exists(state_path),"OUTPUT_EXISTS","State already exists","state_id",409);
    fs::create_directories(state_path.parent_path());
    fs::rename(final_directory/"state.json",state_path);
    write_text(final_directory/"COMMITTED","1\n");
}
}

Json Workflow::simulate_dispatch(const Json &request, const std::string &run_id) {
    fields(request.at("dispatch"),"dispatch",{"type","parameters"},{"type","parameters"});
    text_fields(request.at("dispatch"),"dispatch",{"type"});
    require(request.contains("reservoir"),"MISSING_DISPATCH_FIELD","Required field missing","reservoir");
    require(!request.at("dataset").contains("outflow_cms"),"RELEASE_SOURCE_CONFLICT","Do not provide total outflow with dispatch","dataset.outflow_cms");
    require(!request.at("dataset").contains("inflow_cms"),"INFLOW_SOURCE_CONFLICT","Inflow is generated by the selected XAJ model","dataset.inflow_cms");
    std::string type = request.at("dispatch").at("type");
    require(type == "manual" || type == "rule","INVALID_DISPATCH_TYPE","Use manual or rule","dispatch.type");
    const auto &parameters = request.at("dispatch").at("parameters");
    if (type == "manual") fields(parameters,"dispatch.parameters",{"gate_opening_m"},{"gate_opening_m"});
    else fields(parameters,"dispatch.parameters",{"rules","default_action","gate_allocation","on_unreachable_target"},{"rules","default_action"});
    std::string model_id = request.at("model_id"); check_id(model_id,"model_id");
    auto registry = read_json(safe_path(root,fs::path("outputs/model_registry")/(model_id+".json")));
    auto model = read_json(safe_path(root,registry.at("model_path").get<std::string>()));
    require(digest(model.dump()) == registry.at("model_sha256"),"MODEL_HASH_MISMATCH","Model package has changed","model_id",409);
    require(compatible_implementation(model),"MODEL_VERSION_MISMATCH","Model implementation is incompatible","model_id",409);
    std::string step = model.at("time-step");
    require(request.value("time-step",step) == step,"MODEL_TIME_STEP_MISMATCH","Dispatch requires daily or native-hourly package; no daily transfer","time-step");
    bool hourly = step == "h";
    require((hourly && model.at("model_variant") == "xaj_hourly_native_multievent_v1" && model.at("parameter_semantics") == "native_hourly") ||
        (!hourly && step == "d" && model.at("model_variant") == "xaj_daily_3source_linear_v1"),"MODEL_TIME_STEP_MISMATCH","Unsupported model variant");
    auto config = model.at("configuration");
    auto data = load_dataset(request.at("dataset"),false,root,model_table_configuration(model),hourly ? 3600 : day_seconds);
    std::string pet_source; prepare_pet(data,config,pet_source);
    require(hourly ? pet_source == "provided_pet" : Json(pet_source) == model.at("pet_source"),"INPUT_SOURCE_INCOMPATIBLE","PET source differs from trained policy");
    int64_t start = request.contains("start-time") ? parse_time(request.at("start-time")) : data.times.front();
    int64_t end_time = request.contains("end-time") ? parse_time(request.at("end-time")) : data.times.back()+data.step_seconds;
    require(start < end_time,"INVALID_PERIOD","End must follow start");
    size_t begin = boundary(data,start), end = boundary(data,end_time), run_begin = begin;
    Inputs inputs{root};
    const auto &settings = request.at("reservoir");
    auto reservoir = load_reservoir(settings,inputs);
    std::string reservoir_hash = digest(reservoir.identity.dump());
    Json policy = request.at("dispatch");
    if (type == "manual") policy["parameters"] = {{"control","complete_gate_opening_per_step"}};
    std::string policy_hash = digest(policy.dump());
    auto initial = model.at("initial_state").get<std::vector<double>>();
    Json initial_level = settings.value("initial_water_level_m",Json(nullptr));
    Dataset daily;
    Json initialization;
    if (request.contains("state_id")) {
        require(!request.contains("initialization"),"INITIAL_STATE_CONFLICT","Choose state or initialization");
        std::string id = request.at("state_id"); check_id(id,"state_id");
        auto state = read_json(safe_path(root,fs::path("outputs/states")/(id+".json")));
        require(state.value("schema_version","") == "dispatch-1" && state.at("model_sha256") == registry.at("model_sha256") &&
            state.at("model_id") == model_id && state.at("time-step") == step && state.at("reservoir_sha256") == reservoir_hash &&
            state.at("dispatch_policy_sha256") == policy_hash && state.at("dispatch_implementation_sha256") == HYDRO_IMPLEMENTATION_SHA256,
            "STATE_MODEL_MISMATCH","Dispatch state, policy or reservoir differs","state_id",409);
        std::string prior_run = state.at("run_id"); check_id(prior_run,"state.run_id");
        require(fs::exists(safe_path(root,fs::path("outputs/runs")/prior_run/"COMMITTED")),"STATE_NOT_COMMITTED","Run was not committed","state_id",409);
        require(parse_time(state.at("time")) == start,"STATE_TIME_MISMATCH","State time must equal start","state_id",409);
        initial = state.at("catchment_state").get<std::vector<double>>();
        if (!initial_level.is_null()) require(std::abs(initial_level.get<double>()-state.at("reservoir_water_level_m").get<double>()) <= 1e-8,
            "INITIAL_STATE_CONFLICT","Initial level differs from saved state");
        initial_level = state.at("reservoir_water_level_m");
        initialization = {{"kind","dispatch_state"},{"state_id",id}};
    } else if (hourly) {
        require(request.contains("initialization"),"INITIAL_STATE_REQUIRED","Provide daily initialization or dispatch state");
        require(!request.at("initialization").at("dataset").contains("outflow_cms"),"RELEASE_SOURCE_CONFLICT","Initialization only drives XAJ");
        daily = load_dataset(request.at("initialization").at("dataset"),false,root,model_table_configuration(model));
        std::string daily_pet; prepare_pet(daily,config,daily_pet);
        require(daily_pet == model.at("initialization_pet_source"),"INPUT_SOURCE_INCOMPATIBLE","Daily PET source differs");
        const auto &input_policy = model.at("input_policy");
        int64_t phase = (input_policy.at("daily_start_hour_local").get<int64_t>()*3600 -
            input_policy.at("utc_offset_minutes").get<int64_t>()*60 + day_seconds)%day_seconds;
        require(daily.times.size() == model.at("warmup_daily_steps").get<size_t>() &&
            daily.times.back()+day_seconds == data.times.front(),"INITIALIZATION_TIME_MISMATCH","Daily warmup length/end differs");
        require((daily.times.front()%day_seconds+day_seconds)%day_seconds == phase &&
            (data.times.front()%day_seconds+day_seconds)%day_seconds == phase,"INITIALIZATION_CALENDAR_MISMATCH","Daily phase differs");
        auto equivalent = model.at("parameters").get<std::vector<double>>();
        double release = equivalent[9]+equivalent[10];
        require(release > 0 && release < 1,"INVALID_PARAMETERS","Hourly KI+KG must lie strictly between zero and one");
        double daily_release = -std::expm1(24*std::log1p(-release));
        require(daily_release > 0 && daily_release < 1,"INVALID_PARAMETERS","Daily-equivalent release not representable");
        equivalent[9] = daily_release * equivalent[9] / release;
        equivalent[10] = daily_release * equivalent[10] / release;
        for (size_t index = 11; index < 14; ++index) equivalent[index] = std::pow(equivalent[index],24);
        std::vector<double> warmed;
        run_core(daily,0,daily.times.size(),equivalent,config.at("area_km2"),initial,warmed);
        initial = warmed; run_begin = 0;
        initialization = {{"kind","daily_equivalent_then_native_hourly"},{"daily_steps",daily.times.size()}};
    } else {
        require(!request.contains("initialization"),"INITIAL_STATE_CONFLICT","Daily warmup belongs in pre-start forcing");
        int64_t warmup = model.at("warmup_steps");
        require(start-data.times.front() >= warmup*day_seconds,"INITIAL_STATE_REQUIRED","Daily pre-start warmup forcing required");
        run_begin = boundary(data,start-warmup*day_seconds);
        initialization = {{"kind","daily_pre_start_warmup"},{"steps",warmup}};
    }
    require(initial_level.is_number() && std::isfinite(initial_level.get<double>()),"INITIAL_STATE_REQUIRED","Finite initial water level required");
    double level = initial_level;
    double initial_storage = 0; char error[512]{};
    require(gh_curve_lookup(reservoir.levels.size(),reservoir.levels.data(),reservoir.volumes.data(),level,&initial_storage,error,sizeof(error)) == GH_OK,
        "STORAGE_OUT_OF_RANGE",error);
    auto other = time_values(settings.at("other_outflow_cms"),"other_outflow_cms",data,begin,end,inputs,"reservoir.other_outflow_cms");
    std::vector<std::vector<double>> manual;
    std::vector<double> allocation(reservoir.gates.size(),0);
    int32_t target_relation = -1;
    double minimum = 0, maximum = 0;
    if (type == "manual") {
        const auto &openings = parameters.at("gate_opening_m");
        require(openings.is_object() && openings.size() == reservoir.gates.size(),"GATE_COVERAGE","Specify every gate");
        for (const auto &gate : reservoir.gates) {
            require(openings.contains(gate.id),"MISSING_DISPATCH_FIELD","Every gate required","dispatch.parameters.gate_opening_m."+gate.id);
            manual.push_back(time_values(openings.at(gate.id),"gate_opening_m",data,begin,end,inputs,"dispatch.parameters.gate_opening_m."+gate.id));
        }
    } else {
        const auto &rules = parameters.at("rules");
        require(rules.is_array() && rules.size() <= 256,"INVALID_RULE","At most 256 rules supported");
        std::set<std::string> ids_seen;
        bool has_target = parameters.at("default_action").contains("target_outflow_cms");
        for (const auto &rule : rules) {
            fields(rule,"dispatch.parameters.rules",{"id","when","action"},{"id","when","action"});
            text_fields(rule,"dispatch.parameters.rules",{"id"});
            std::string id = rule.at("id"); check_id(id,"rule.id");
            require(ids_seen.insert(id).second && id != "default","INVALID_RULE","Unique non-default rule ID required");
            conditions(rule.at("when"),level,0); validate_action(rule.at("action"),reservoir);
            has_target = has_target || rule.at("action").contains("target_outflow_cms");
        }
        validate_action(parameters.at("default_action"),reservoir);
        if (has_target) require(parameters.contains("gate_allocation") && parameters.contains("on_unreachable_target"),
            "MISSING_DISPATCH_FIELD","Target actions require allocation and unreachable policy","dispatch.parameters");
        if (parameters.contains("on_unreachable_target")) require(parameters.at("on_unreachable_target") == "error",
            "INVALID_TARGET_POLICY","Only error on unreachable target supported","dispatch.parameters.on_unreachable_target");
        if (parameters.contains("gate_allocation")) {
            const auto &allocator = parameters.at("gate_allocation");
            fields(allocator,"dispatch.parameters.gate_allocation",{"mode","gate_ids"},{"mode","gate_ids"});
            require(allocator.at("mode") == "equal_opening","INVALID_ALLOCATION","Only equal_opening supported");
            require(allocator.at("gate_ids").is_array(),"INVALID_ALLOCATION","Gate array required");
            auto ids = allocator.at("gate_ids").get<std::vector<std::string>>();
            require(!ids.empty(),"INVALID_ALLOCATION","Allocation gate set cannot be empty");
            maximum = std::numeric_limits<double>::max();
            for (const auto &id : ids) {
                size_t index = gate_index(reservoir.gates,id);
                require(allocation[index] == 0,"INVALID_ALLOCATION","Duplicate allocation gate");
                allocation[index] = 1;
                minimum = std::max(minimum,reservoir.gates[index].minimum);
                maximum = std::min(maximum,reservoir.gates[index].maximum);
            }
            if (has_target) require(gh_dispatch_select(allocation.size(),allocation.data(),reservoir.relations.size(),reservoir.masks.data(),
                reservoir.modes.data(),&target_relation,error,sizeof(error)) == GH_OK,"RELATION_NOT_MATCHED",error);
        }
    }
    auto save = request.value("save_path",Json::object());
    std::map<std::string,fs::path> paths;
    std::set<fs::path> distinct;
    for (const auto &field : {"inflow","outflow","water_level","dispatch"}) {
        auto path = output_path(root,save,field,fs::path("outputs/sim")/model_id/field,run_id);
        require(distinct.insert(path).second,"OUTPUT_PATH_CONFLICT","All output paths must differ","save_path"); paths[field] = path;
    }
    std::vector<double> final_state;
    auto outputs = run_core(data,run_begin,end,model.at("parameters").get<std::vector<double>>(),config.at("area_km2"),initial,final_state,hourly);
    Json series = {{"time",Json::array()},{"time_end",Json::array()},{"inflow_cms",Json::array()},
        {"outflow_cms",Json::array()},{"water_level_m",Json::array()},{"storage_m3",Json::array()},
        {"target_outflow_cms",Json::array()},{"gate_opening_m",Json::object()},
        {"matched_rule_id",Json::array()},{"matched_relation_id",Json::array()}};
    for (const auto &gate : reservoir.gates) series["gate_opening_m"][gate.id] = Json::array();
    std::ostringstream level_csv, outflow_csv, dispatch_csv;
    level_csv << std::setprecision(17) << "time_end,water_level_m,storage_m3,outflow_cms,water_balance_residual_m3\n";
    outflow_csv << std::setprecision(17) << "time,time_end,outflow_cms,outflow_volume_m3,gate_outflow_cms,other_outflow_cms\n";
    dispatch_csv << std::setprecision(17) << "time,time_end,matched_rule_id,matched_relation_id,target_outflow_cms,actual_outflow_cms,target_error_cms";
    for (const auto &gate : reservoir.gates) dispatch_csv << ',' << gate.id << "_opening_m";
    dispatch_csv << '\n';
    double storage = initial_storage, maximum_residual = 0, inflow_volume = 0, outflow_volume = 0;
    for (size_t index = begin; index < end; ++index) {
        double inflow = outputs[(index-run_begin)*GH_XAJ_OUTPUT_COUNT];
        std::vector<double> openings(reservoir.gates.size(),0);
        Json target = nullptr;
        std::string rule_id;
        int32_t relation_index = -1;
        if (type == "manual") {
            for (size_t gate = 0; gate < openings.size(); ++gate) openings[gate] = manual[gate][index-begin];
            relation_index = select_relation(reservoir,openings);
        } else {
            Json action = parameters.at("default_action"); rule_id = "default";
            for (const auto &rule : parameters.at("rules")) if (conditions(rule.at("when"),level,inflow)) {
                action = rule.at("action"); rule_id = rule.at("id"); break;
            }
            if (action.contains("target_outflow_cms")) {
                target = action.at("target_outflow_cms"); relation_index = target_relation; openings = allocation;
            } else { openings = action_openings(action,reservoir); relation_index = select_relation(reservoir,openings); }
        }
        gh_discharge_table table{};
        if (relation_index >= 0) table = reservoir.relations[relation_index].view();
        double opening = 0;
        for (double current : openings) opening = std::max(opening,current);
        double min_opening = target.is_null() ? opening : minimum;
        double max_opening = target.is_null() ? opening : maximum;
        double result[GH_DISPATCH_RESULT_COUNT]{};
        auto status = gh_dispatch_step(reservoir.levels.size(),reservoir.levels.data(),reservoir.volumes.data(),
            relation_index < 0 ? nullptr : &table,level,inflow,other[index-begin],reservoir.net,data.step_seconds,
            opening,target.is_null() ? -1.0 : target.get<double>(),min_opening,max_opening,reservoir.limits.data(),result,error,sizeof(error));
        require(status == GH_OK,"DISPATCH_NUMERICAL_FAILURE",format_time(data.times[index])+" rule="+rule_id+": "+error,"dispatch");
        if (!target.is_null()) {
            for (size_t gate = 0; gate < openings.size(); ++gate) openings[gate] = allocation[gate]*result[GH_DISPATCH_OPENING];
            relation_index = select_relation(reservoir,openings);
        }
        level = result[GH_DISPATCH_LEVEL]; storage = result[GH_DISPATCH_STORAGE];
        maximum_residual = std::max(maximum_residual,std::abs(result[GH_DISPATCH_BALANCE]));
        inflow_volume += inflow*data.step_seconds; outflow_volume += result[GH_DISPATCH_OUTFLOW]*data.step_seconds;
        std::string time = format_time(data.times[index]), time_end = format_time(data.times[index]+data.step_seconds);
        Json relation_id = relation_index < 0 ? Json(nullptr) : Json(reservoir.relations[relation_index].id);
        series["time"].push_back(time); series["time_end"].push_back(time_end);
        series["inflow_cms"].push_back(inflow); series["outflow_cms"].push_back(result[GH_DISPATCH_OUTFLOW]);
        series["water_level_m"].push_back(level); series["storage_m3"].push_back(storage);
        series["target_outflow_cms"].push_back(target); series["matched_rule_id"].push_back(rule_id.empty() ? Json(nullptr) : Json(rule_id));
        series["matched_relation_id"].push_back(relation_id);
        level_csv << time_end << ',' << level << ',' << storage << ',' << result[2] << ',' << result[5] << '\n';
        outflow_csv << time << ',' << time_end << ',' << result[2] << ',' << result[2]*data.step_seconds << ',' << result[3] << ',' << other[index-begin] << '\n';
        dispatch_csv << time << ',' << time_end << ',' << rule_id << ',' << (relation_index < 0 ? "" : reservoir.relations[relation_index].id) << ',';
        if (!target.is_null()) dispatch_csv << target.get<double>();
        dispatch_csv << ',' << result[2] << ',';
        if (!target.is_null()) dispatch_csv << result[2]-target.get<double>();
        for (size_t gate = 0; gate < openings.size(); ++gate) {
            series["gate_opening_m"][reservoir.gates[gate].id].push_back(openings[gate]); dispatch_csv << ',' << openings[gate];
        }
        dispatch_csv << '\n';
    }
    std::string state_id = run_id+"_state";
    Json state = {{"schema_version","dispatch-1"},{"run_id",run_id},{"model_id",model_id},{"model_sha256",registry.at("model_sha256")},
        {"time-step",step},{"time",format_time(end_time)},{"catchment_state",final_state},{"reservoir_water_level_m",level},
        {"reservoir_storage_m3",storage},{"reservoir_sha256",reservoir_hash},{"dispatch_policy_sha256",policy_hash},
        {"dispatch_implementation_sha256",HYDRO_IMPLEMENTATION_SHA256},{"last_gate_opening_m",Json::object()}};
    for (const auto &gate : reservoir.gates) state["last_gate_opening_m"][gate.id] = series["gate_opening_m"][gate.id].back();
    Json water_balance = {{"initial_water_level_m",initial_level},{"initial_storage_m3",initial_storage},{"final_water_level_m",level},
        {"final_storage_m3",storage},{"maximum_balance_residual_m3",maximum_residual},{"inflow_volume_m3",inflow_volume},
        {"outflow_volume_m3",outflow_volume},{"cumulative_balance_residual_m3",storage-initial_storage-inflow_volume+outflow_volume-reservoir.net*(end-begin)}};
    Json response = {{"run_id",run_id},{"model_id",model_id},{"time-step",step},{"status","completed"},{"release_mode","dispatch"},
        {"dispatch_type",type},{"professional_acceptance","pending"},{"dispatch_validation","limited_numerical_validation"},
        {"start-time",format_time(start)},{"end-time",format_time(end_time)},{"initialization",initialization},
        {"state_id",state_id},{"state_time",format_time(end_time)},{"series",series},{"water_balance",water_balance},
        {"reservoir_sha256",reservoir_hash},{"dispatch_policy_sha256",policy_hash},{"effective_reservoir",reservoir.identity},
        {"dispatch_implementation_sha256",HYDRO_IMPLEMENTATION_SHA256},{"hydro_numerical_sha256",HYDRO_NUMERICAL_SHA256},
        {"compiler",HYDRO_COMPILER_VERSION},{"sources",data.sources},{"reservoir_sources",inputs.sources},
        {"numerics",{{"method","implicit_trapezoid_bisection"},{"max_internal_step_seconds",300},{"refinement_limit",10},
            {"level_tolerance_m",1e-5},{"target_absolute_tolerance_cms",1e-3},{"gate_control","constant_opening_per_external_step"}}},
        {"warnings",{"New dispatch is not covered by previous hydrological acceptance", "Free-outflow applicability and gate grouping must be supported by source records",
            "Zero closed-gate leakage is an explicit scenario; no automatic single-gate summation", "External mean inflow is constant within each model step"}}};
    std::map<fs::path,std::string> files = {{paths.at("inflow"),inflow_csv(data,outputs,run_begin,begin,end)},
        {paths.at("outflow"),outflow_csv.str()},{paths.at("water_level"),level_csv.str()},{paths.at("dispatch"),dispatch_csv.str()}};
    for (const auto &entry : paths) response[entry.first] = entry.second.string();
    commit_run(root,run_id,files,request,response,state,data,daily,inputs);
    return response;
}
}
