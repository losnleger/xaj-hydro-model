#include "service.hpp"
#include <httplib.h>
#include <curl/curl.h>
#include <iostream>
#include <mutex>

int main(int argument_count, char **arguments) {
    using namespace hydro;
    if (argument_count == 2 && std::string(arguments[1]) == "--version") {
        std::cout << "hydro_model " << HYDRO_VERSION << "; C ABI " << gh_abi_version() << '\n';
        return 0;
    }
    if (argument_count == 2 && std::string(arguments[1]) == "--capabilities") {
        std::cout << R"({"version":")" << HYDRO_VERSION << R"(","stage":"native_daily_hourly_dispatch_api","optimizer":"DE/rand/1/bin","continuous_daily_xaj":true,"http_api":true,"routes":["POST /train-val","POST /simulations"],"inputs":["arrays","local_CSV_XLSX_XLS","CSV_URL","XLSX_URL","XLS_URL"],"response_series":true,"basin_configuration":true,"time_steps":["d","h"],"calibration_time_steps":["d","h"],"hourly_modes":["exploratory_daily_parameter_transfer","native_hourly_multievent_calibration"],"dispatch":{"types":["manual","rule"],"time_steps":["d","native_h"],"relation_matching":"exact_gate_set","single_gate_sum":false,"validation":"limited_numerical"},"professional_acceptance":"per_model_and_dispatch_scope"})" << '\n';
        return 0;
    }
    try {
        fs::path root = fs::current_path();
        fs::path config = "config/service_example.json";
        std::string host = "127.0.0.1";
        int port = 8080;
        require(argument_count >= 2 && std::string(arguments[1]) == "--serve", "INVALID_ARGUMENT", "Usage: hydro_model --serve --data-root PATH --config PATH [--host 127.0.0.1] [--port 8080]");
        for (int index = 2; index < argument_count; index += 2) {
            require(index + 1 < argument_count, "INVALID_ARGUMENT", "Missing option value");
            std::string option = arguments[index];
            if (option == "--data-root") root = arguments[index + 1];
            else if (option == "--config") config = arguments[index + 1];
            else if (option == "--host") host = arguments[index + 1];
            else if (option == "--port") port = std::stoi(arguments[index + 1]);
            else throw std::runtime_error("Unknown option: " + option);
        }
        require(port > 0 && port <= 65535, "INVALID_ARGUMENT", "Invalid port");
        if (config.is_relative()) config = root / config;
        require(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK, "STARTUP_FAILED", "libcurl initialization failed");
        Workflow workflow(root,config);
        std::mutex computation;
        std::map<std::string,std::pair<std::string,Json>> idempotency;
        httplib::Server server;
        server.new_task_queue = [] { return new httplib::ThreadPool(4, 4); };
        server.set_payload_max_length(16 * 1024 * 1024);
        server.set_read_timeout(30,0);
        server.set_write_timeout(60,0);
        auto handler = [&](const httplib::Request &request, httplib::Response &response) {
            auto run_id = identifier();
            response.set_header("X-Run-Id",run_id);
            auto fail = [&](int status, const std::string &code, const std::string &message, const std::string &field) {
                response.status = status;
                response.set_content(Json({{"error",{{"code",code},{"message",message},{"field",field},{"run_id",run_id}}}}).dump(),"application/json; charset=utf-8");
            };
            try {
                require(request.get_header_value("Content-Type").rfind("application/json",0) == 0,
                    "UNSUPPORTED_MEDIA_TYPE", "Content-Type must be application/json", "", 415);
                auto payload = Json::parse(request.body);
                std::unique_lock<std::mutex> lock(computation,std::try_to_lock);
                require(lock.owns_lock(), "SERVICE_BUSY", "A model computation is running; retry later", "", 503);
                auto key = request.get_header_value("Idempotency-Key");
                auto hash = digest(request.path + "\n" + payload.dump());
                Json result;
                if (!key.empty() && idempotency.count(key)) {
                    require(idempotency.at(key).first == hash, "IDEMPOTENCY_CONFLICT", "Key was used with a different request", "Idempotency-Key", 409);
                    result = idempotency.at(key).second;
                } else {
                    require(idempotency.size() < 10000 || key.empty(), "IDEMPOTENCY_CAPACITY", "Restart service to reset development request cache", "", 503);
                    result = workflow.execute(request.path,payload,run_id);
                    if (!key.empty()) idempotency[key] = {hash,result};
                }
                response.set_content(result.dump(),"application/json; charset=utf-8");
            } catch (const Failure &error) { fail(error.status,error.code,error.what(),error.field); }
            catch (const Json::exception &error) { fail(400,"INVALID_JSON_FIELD",error.what(),""); }
            catch (const std::invalid_argument &error) { fail(400,"INVALID_FIELD",error.what(),""); }
            catch (const std::out_of_range &error) { fail(400,"INVALID_FIELD",error.what(),""); }
            catch (const std::exception &error) {
                std::cerr << run_id << ": " << error.what() << '\n';
                fail(500,"INTERNAL_ERROR","Computation or storage failed; inspect server log","");
            }
        };
        server.Post("/train-val",handler);
        server.Post("/simulations",handler);
        server.set_error_handler([](const httplib::Request &, httplib::Response &response) {
            if (response.body.empty()) response.set_content(Json({{"error",{{"code","HTTP_ERROR"},{"message","Unsupported route, method or HTTP request"},{"field",""},{"run_id",identifier()}}}}).dump(),"application/json");
        });
        std::cout << "hydro_model API listening on http://" << host << ':' << port << "; data_root=" << fs::absolute(root) << std::endl;
        require(server.listen(host,port), "LISTEN_FAILED", "Cannot bind HTTP address/port");
        curl_global_cleanup();
        return 0;
    } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 2; }
}
