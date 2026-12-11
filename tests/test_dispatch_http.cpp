#include "hydro_core.h"
#include "hydro_hourly_fitted.h"
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

using Json = nlohmann::json;
namespace fs = std::filesystem;

static void check(bool value, const std::string &message) {
    if (!value) throw std::runtime_error(message);
}

static void write(const fs::path &path, const std::string &value) {
    fs::create_directories(path.parent_path());
    std::ofstream stream(path); stream.exceptions(std::ios::badbit|std::ios::failbit); stream << value;
}

static Json read(const fs::path &path) { std::ifstream stream(path); return Json::parse(stream); }

struct Process {
#ifdef _WIN32
    PROCESS_INFORMATION process{};
    Process(const fs::path &executable, const fs::path &root, int port) {
        std::wstring command = L"\""+executable.wstring()+L"\" --serve --data-root \""+root.wstring()+L"\" --config config.json --port "+std::to_wstring(port);
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        check(CreateProcessW(nullptr,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process),"CreateProcess");
    }
    ~Process() { TerminateProcess(process.hProcess,0); WaitForSingleObject(process.hProcess,5000); CloseHandle(process.hThread); CloseHandle(process.hProcess); }
#else
    pid_t process;
    Process(const fs::path &executable, const fs::path &root, int port) {
        process = fork(); check(process >= 0,"fork");
        if (process == 0) {
            std::string number = std::to_string(port);
            execl(executable.c_str(),executable.c_str(),"--serve","--data-root",root.c_str(),"--config","config.json","--port",number.c_str(),nullptr);
            _exit(127);
        }
    }
    ~Process() { kill(process,SIGTERM); waitpid(process,nullptr,0); }
#endif
};

static std::string timestamp(int day, int hour = 0) {
    std::ostringstream stream;
    stream << "2020-01-" << std::setfill('0') << std::setw(2) << day << 'T' << std::setw(2) << hour << ":00:00Z";
    return stream.str();
}

static std::vector<double> core(const Json &config, const std::vector<double> &rain, const std::vector<double> &pet,
    const std::vector<double> &parameters, std::vector<double> &state, bool hourly) {
    std::vector<double> output(rain.size()*10), final(8);
    char error[512]{};
    auto function = hourly ? gh_xaj_hourly_native : gh_xaj_daily;
    check(function(rain.size(),14,parameters.data(),config.at("area_km2"),rain.data(),pet.data(),8,state.data(),
        final.data(),output.size(),output.data(),error,sizeof(error)) == GH_OK,error);
    state = final;
    std::vector<double> flows;
    for (size_t index = 0; index < rain.size(); ++index) flows.push_back(output[index*10]);
    return flows;
}

static Json reservoir() {
    Json gates = Json::array();
    for (const auto &id : {"gate_1","gate_2"}) gates.push_back({{"id",id},{"width_m",5},{"height_m",4},
        {"sill_elevation_m",80},{"min_opening_m",0},{"max_opening_m",4}});
    Json relations = Json::array();
    for (const auto &id : {"gate_1","gate_2"}) relations.push_back({{"id",std::string("single_")+id},{"gate_ids",{id}},
        {"opening_mode","single"},{"hydraulic_condition","free_outflow"},{"path","single.csv"}});
    relations.push_back({{"id","double"},{"gate_ids",{"gate_1","gate_2"}},{"opening_mode","equal"},
        {"hydraulic_condition","free_outflow"},{"path","double.csv"}});
    return {{"config_id","synthetic_dispatch_v1"},{"initial_water_level_m",100},{"water_level_datum","synthetic"},
        {"curve_path","curve.csv"},{"design_flood_level_m",120},{"other_outflow_cms",0},
        {"other_net_volume_m3_per_step",0},{"other_net_basis","synthetic explicit zero"},{"gates",gates},
        {"discharge_relations",relations},{"discharge_matching",{{"mode","auto"},{"allow_single_gate_sum",false},{"out_of_range","error"}}},
        {"limits",{{"min_water_level_m",80},{"max_water_level_m",140},{"min_outflow_cms",0},{"max_outflow_cms",1000},{"on_violation","error"}}}};
}

int main(int argc, char **argv) {
    try {
        check(argc == 4,"Expected executable, source and artifact root");
        fs::path root = fs::absolute(fs::path(argv[3])/std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
        auto config = read(fs::path(argv[2])/"config/service_example.json");
        config["reservoir"]["curve_path"] = "curve.csv";
        config["calibration"]["population_size"] = 12; config["calibration"]["max_evaluations"] = 120;
        write(root/"config.json",config.dump(2));
        write(root/"curve.csv","water_level_m,storage_m3,area_m2\n80,0,10000000\n100,200000000,10000000\n120,400000000,10000000\n140,600000000,10000000\n");
        for (int multiple : {1,2}) {
            std::ostringstream table; table << "water_level_m,gate_opening_m,outflow_cms\n";
            for (double opening : {0.0,0.5,1.0,2.0,4.0}) for (double level : {80.0,100.0,120.0,140.0})
                table << level << ',' << opening << ',' << (level-80)*opening*0.02*multiple << '\n';
            write(root/(multiple == 1 ? "single.csv" : "double.csv"),table.str());
        }
        auto probe = ::socket(AF_INET,SOCK_STREAM,0);
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(::bind(probe,reinterpret_cast<sockaddr *>(&address),sizeof(address)) == 0,"Free port bind");
        socklen_t address_length = sizeof(address);
        check(::getsockname(probe,reinterpret_cast<sockaddr *>(&address),&address_length) == 0,"Free port query");
        int port = ntohs(address.sin_port);
        httplib::detail::close_socket(probe);
        Process process(fs::absolute(argv[1]),root,port);
        httplib::Client client("127.0.0.1",port); client.set_read_timeout(120,0);
        bool ready = false;
        for (int attempt = 0; attempt < 100; ++attempt) {
            if (client.Get("/")) { ready = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        check(ready,"Service did not start");
        auto call = [&](const std::string &route, const Json &request, int expected = 200) {
            auto response = client.Post(route,request.dump(),"application/json");
            check(response != nullptr,"HTTP transport");
            check(response->status == expected,"HTTP status "+std::to_string(response->status)+": "+response->body);
            return Json::parse(response->body);
        };
        Json daily = {{"time",Json::array()},{"precip_mm",Json::array()},{"pet_mm",Json::array()}};
        std::vector<double> rain, pet;
        for (int day = 1; day <= 30; ++day) {
            daily["time"].push_back(timestamp(day)); rain.push_back(day%5 == 0 ? 20 : 0); pet.push_back(1);
        }
        daily["precip_mm"] = rain; daily["pet_mm"] = pet;
        auto initial = config.at("initial_state").get<std::vector<double>>();
        auto parameters = config.at("initial_parameters").get<std::vector<double>>();
        daily["inflow_cms"] = core(config,rain,pet,parameters,initial,false);
        Json train = {{"time-step","d"},{"warmup",true},{"warmup-time",2},
            {"train-start-time",timestamp(3)},{"train-end-time",timestamp(10)},
            {"val-start-time",timestamp(10)},{"val-end-time",timestamp(15)},
            {"dataset",daily},{"save_model",{{"id","dispatch_daily"}}}};
        auto trained = call("/train-val",train);
        check(trained.at("metrics").at("train").at("NSE") == 1,"Daily exact calibration fixture");
        daily.erase("inflow_cms");
        Json manual = {{"model_id","dispatch_daily"},{"time-step","d"},{"start-time",timestamp(20)},
            {"end-time",timestamp(23)},{"dataset",daily},{"reservoir",reservoir()},
            {"dispatch",{{"type","manual"},{"parameters",{{"gate_opening_m",{{"gate_1",{0,0.5,0.5}},{"gate_2",{0,0,0.5}}}}}}}}};
        auto response = call("/simulations",manual);
        check(response["series"]["matched_relation_id"] == Json::array({nullptr,"single_gate_1","double"}),"Auto relation sequence");
        check(response["series"]["outflow_cms"][0] == 0,"Closed output");
        check(response["professional_acceptance"] == "pending","No inherited dispatch acceptance");
        for (const auto &key : {"inflow","outflow","water_level","dispatch"}) check(fs::exists(response.at(key).get<std::string>()),"CSV missing");
        auto state = read(root/"outputs/states"/(response.at("state_id").get<std::string>()+".json"));
        check(state.at("schema_version") == "dispatch-1","Dispatch state schema");
        {
            std::ifstream stream(response.at("outflow").get<std::string>());
            std::string line; std::getline(stream,line);
            for (size_t index = 0; index < 3; ++index) {
                check(static_cast<bool>(std::getline(stream,line)),"Outflow CSV row missing");
                std::istringstream row(line); std::string cell;
                std::getline(row,cell,','); std::getline(row,cell,','); std::getline(row,cell,',');
                check(std::stod(cell) == response["series"]["outflow_cms"][index].get<double>(),"CSV/JSON equality");
            }
        }
        write(root/"gate_2.csv","time,gate_opening_m\n"+timestamp(20)+",0\n"+timestamp(21)+",0\n"+timestamp(22)+",0.5\n");
        auto local_control = manual;
        local_control["dispatch"]["parameters"]["gate_opening_m"]["gate_2"] = "gate_2.csv";
        check(call("/simulations",local_control)["series"] == response["series"],"Control CSV equivalence");
        write(root/"gate_datetime.csv","datetime,gate_opening_m\n"+timestamp(20)+",0\n"+timestamp(21)+",0\n"+timestamp(22)+",0.5\n");
        local_control["dispatch"]["parameters"]["gate_opening_m"]["gate_2"] = "gate_datetime.csv";
        check(call("/simulations",local_control)["series"] == response["series"],"datetime control alias");
        Json invalid = manual;
        invalid["dispatch"]["parameters"]["target_outflow_cms"] = 100;
        check(call("/simulations",invalid,422)["error"]["field"] == "dispatch.parameters.target_outflow_cms","Unknown manual control rejected");
        invalid = manual; invalid["reservoir"]["tailwater_level_m"] = 90;
        check(call("/simulations",invalid,422)["error"]["code"] == "UNKNOWN_DISPATCH_FIELD","Unsupported hydraulic field rejected");
        invalid = manual; invalid["reservoir"].erase("gates");
        check(call("/simulations",invalid,422)["error"]["field"] == "reservoir.gates","Missing field path");
        invalid = manual; invalid["dispatch"]["parameters"]["gate_opening_m"]["gate_1"][0] = "bad";
        check(call("/simulations",invalid,422)["error"]["field"] == "dispatch.parameters.gate_opening_m.gate_1[0]","Array member field path");
        invalid = manual;
        invalid["dataset"]["outflow_cms"] = std::vector<double>(30,0);
        check(call("/simulations",invalid,422)["error"]["code"] == "RELEASE_SOURCE_CONFLICT","Conflicting outflow");
        invalid = manual; invalid["dispatch"]["parameters"]["gate_opening_m"]["gate_2"] = {0,0,0.7};
        check(call("/simulations",invalid,422)["error"]["code"] == "RELATION_NOT_MATCHED","Unequal opening rejected");
        invalid = manual; invalid["save_path"] = {{"inflow","same.csv"},{"outflow","same.csv"}};
        check(call("/simulations",invalid,422)["error"]["code"] == "OUTPUT_PATH_CONFLICT","Output collision");
        Json first = manual; first["end-time"] = timestamp(21);
        first["dispatch"]["parameters"]["gate_opening_m"] = {{"gate_1",0},{"gate_2",0}};
        auto first_response = call("/simulations",first);
        Json second = manual; second["start-time"] = timestamp(21); second["state_id"] = first_response["state_id"];
        second["reservoir"].erase("initial_water_level_m");
        second["dispatch"]["parameters"]["gate_opening_m"] = {{"gate_1",{0.5,0.5}},{"gate_2",{0,0.5}}};
        auto second_response = call("/simulations",second);
        for (size_t index = 0; index < 2; ++index) for (const auto &key : {"inflow_cms","outflow_cms","water_level_m","storage_m3"})
            check(second_response["series"][key][index] == response["series"][key][index+1],"Split state equivalence");
        second["reservoir"]["gates"][0]["width_m"] = 6;
        check(call("/simulations",second,409)["error"]["code"] == "STATE_MODEL_MISMATCH","Changed reservoir rejects state");
        Json rule = manual;
        rule["dispatch"] = {{"type","rule"},{"parameters",{
            {"gate_allocation",{{"gate_ids",{"gate_1","gate_2"}},{"mode","equal_opening"}}},
            {"on_unreachable_target","error"},{"rules",Json::array({{{"id","first"},{"when",{{"water_level_m",{{"gte",90}}}}},{"action",{{"target_outflow_cms",0.3}}}},
                {{"id","second"},{"when",{{"water_level_m",{{"gte",90}}}}},{"action",{{"target_outflow_cms",0.5}}}}})},
            {"default_action",{{"target_outflow_cms",0}}}}}};
        auto rule_response = call("/simulations",rule);
        for (size_t index = 0; index < 3; ++index) {
            check(rule_response["series"]["matched_rule_id"][index] == "first","First-match rule");
            check(std::abs(rule_response["series"]["outflow_cms"][index].get<double>()-0.3) <= 0.001,"Mean target");
            check(rule_response["series"]["gate_opening_m"]["gate_1"][index] == rule_response["series"]["gate_opening_m"]["gate_2"][index],"Equal allocation");
        }
        check(rule_response["series"]["inflow_cms"] == response["series"]["inflow_cms"],"Hydro independent of dispatch");
        auto default_rule = rule; default_rule["dispatch"]["parameters"]["rules"] = Json::array();
        auto default_response = call("/simulations",default_rule);
        check(default_response["series"]["matched_rule_id"][0] == "default" && default_response["series"]["outflow_cms"][0] == 0,"Default action");
        auto opening_rule = default_rule;
        opening_rule["reservoir"]["discharge_relations"].erase(2);
        opening_rule["dispatch"]["parameters"]["default_action"] = {{"gate_opening_m",{{"gate_1",0.5},{"gate_2",0}}}};
        check(call("/simulations",opening_rule)["series"]["matched_relation_id"][0] == "single_gate_1","Opening-only rule ignores unused relation allocation");
        opening_rule["dispatch"]["parameters"].erase("gate_allocation");
        opening_rule["dispatch"]["parameters"].erase("on_unreachable_target");
        check(call("/simulations",opening_rule)["series"]["matched_relation_id"][0] == "single_gate_1","Opening-only rule needs no allocator");
        auto with_other = rule;
        with_other["reservoir"]["other_outflow_cms"] = 0.1;
        with_other["reservoir"]["other_net_volume_m3_per_step"] = 100;
        auto other_response = call("/simulations",with_other);
        check(std::abs(other_response["series"]["outflow_cms"][0].get<double>()-0.3) <= .001,"Target includes other outlet");
        check(std::abs(other_response["water_balance"]["cumulative_balance_residual_m3"].get<double>()) < .01,"Nonzero net counted once");
        invalid = rule; invalid["dispatch"]["parameters"]["rules"][0]["action"]["target_outflow_cms"] = 999;
        check(call("/simulations",invalid,422)["error"]["code"] == "DISPATCH_NUMERICAL_FAILURE","Unreachable target");
        write(root/"blocked","not a directory");
        size_t state_count = static_cast<size_t>(std::distance(fs::directory_iterator(root/"outputs/states"),fs::directory_iterator{}));
        invalid = manual; invalid["save_path"]["water_level"] = "blocked/level.csv";
        call("/simulations",invalid,500);
        check(static_cast<size_t>(std::distance(fs::directory_iterator(root/"outputs/states"),fs::directory_iterator{})) == state_count,"I/O failure cannot commit state");
        Json baseline = manual; baseline.erase("dispatch");
        baseline["reservoir"] = {{"initial_water_level_m",100},{"release_mode","provided"}};
        baseline["dataset"]["outflow_cms"] = std::vector<double>(30,0);
        auto legacy = call("/simulations",baseline);
        check(legacy["series"]["inflow_cms"] == response["series"]["inflow_cms"],"Existing provided-release branch");
        auto native = parameters;
        double release = native[9]+native[10], hourly_release = -std::expm1(std::log1p(-release)/24);
        native[9] *= hourly_release/release; native[10] *= hourly_release/release;
        for (size_t index = 11; index < 14; ++index) native[index] = std::pow(native[index],1.0/24);
        Json events = Json::array();
        for (int event_day : {10,20}) {
            Json init = {{"time",{timestamp(event_day-2),timestamp(event_day-1)}},
                {"precip_mm",{0,0}},{"pet_mm",{1,1}}};
            auto warmed = config.at("initial_state").get<std::vector<double>>();
            core(config,{0,0},{1,1},parameters,warmed,false);
            std::vector<double> event_rain(24,0), event_pet(24,0.04);
            event_rain[3] = 12; event_rain[4] = 6;
            Json times = Json::array();
            for (int hour = 0; hour < 24; ++hour) times.push_back(timestamp(event_day,hour));
            events.push_back({{"id",std::string("event_")+std::to_string(event_day)},
                {"role",event_day == 10 ? "train" : "val"},
                {"dataset",{{"time",times},{"precip_mm",event_rain},{"pet_mm",event_pet},
                    {"inflow_cms",core(config,event_rain,event_pet,native,warmed,true)}}},
                {"initialization",{{"dataset",init}}}});
        }
        Json hourly_train = {{"time-step","h"},{"warmup",true},{"warmup-time",48},
            {"base_model_id","dispatch_daily"},{"tune_parameters",{"CS"}},
            {"train-start-time",timestamp(10)},{"train-end-time",timestamp(11)},
            {"val-start-time",timestamp(20)},{"val-end-time",timestamp(21)},
            {"input_policy",{{"forcing_interval","start"},{"pet_policy","synthetic"},{"basis","synthetic API test"},
                {"daily_start_hour_local",0},{"utc_offset_minutes",0}}},
            {"events",events},{"save_model",{{"id","dispatch_hourly"}}}};
        hourly_train["reservoir"] = {{"other_net_volume_m3_per_step",0},{"other_net_basis","synthetic zero"}};
        call("/train-val",hourly_train);
        Json hourly_request = rule;
        hourly_request["model_id"] = "dispatch_hourly"; hourly_request["time-step"] = "h";
        hourly_request["start-time"] = timestamp(20); hourly_request["end-time"] = timestamp(21);
        hourly_request["dataset"] = events[1]["dataset"]; hourly_request["dataset"].erase("inflow_cms");
        hourly_request["initialization"] = events[1]["initialization"];
        auto hourly_response = call("/simulations",hourly_request);
        check(hourly_response["series"]["time"].size() == 24,"Native hourly coupling");
        auto hourly_legacy = hourly_request; hourly_legacy.erase("dispatch");
        hourly_legacy["reservoir"] = {{"initial_water_level_m",100},{"release_mode","provided"}};
        hourly_legacy["dataset"]["outflow_cms"] = std::vector<double>(24,0);
        check(call("/simulations",hourly_legacy)["series"]["inflow_cms"] == hourly_response["series"]["inflow_cms"],"Exact hourly initialization parity");
        auto hourly_manual = hourly_request;
        hourly_manual["dispatch"] = {{"type","manual"},{"parameters",{{"gate_opening_m",{{"gate_1",0.5},{"gate_2",0.5}}}}}};
        auto hourly_manual_response = call("/simulations",hourly_manual);
        check(hourly_manual_response["series"]["inflow_cms"] == hourly_response["series"]["inflow_cms"],"Hourly hydro unchanged");
        auto hourly_first = hourly_request; hourly_first["end-time"] = timestamp(20,12);
        auto hourly_first_response = call("/simulations",hourly_first);
        auto hourly_second = hourly_request; hourly_second["start-time"] = timestamp(20,12);
        hourly_second.erase("initialization"); hourly_second["reservoir"].erase("initial_water_level_m");
        hourly_second["state_id"] = hourly_first_response["state_id"];
        auto hourly_second_response = call("/simulations",hourly_second);
        for (size_t index = 0; index < 12; ++index) for (const auto &key : {"inflow_cms","outflow_cms","water_level_m","storage_m3"})
            check(hourly_second_response["series"][key][index] == hourly_response["series"][key][index+12],"Hourly split state equivalence");
        write(root/"manual_request.json",manual.dump(2)); write(root/"rule_request.json",rule.dump(2));
        write(root/"verified_daily_manual.json",response.dump(2));
        write(root/"verified_daily_rule.json",rule_response.dump(2));
        write(root/"verified_hourly_rule.json",hourly_response.dump(2));
        std::cout << "Native HTTP train, manual/rule, daily/hourly, resume and error tests passed; artifacts=" << root << '\n';
    } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
