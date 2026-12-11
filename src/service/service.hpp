#pragma once
#include "hydro_core.h"
#include "hydro_hourly.h"
#include "hydro_hourly_fitted.h"
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace hydro {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr int64_t day_seconds = 86400;
inline const std::vector<std::string> parameter_names =
    {"K","B","IM","UM","LM","DM","C","SM","EX","KI","KG","CS","CI","CG"};

struct Failure : std::runtime_error {
    int status;
    std::string code;
    std::string field;
    Failure(int status_value, std::string code_value, std::string message, std::string field_value = "")
        : std::runtime_error(message), status(status_value), code(std::move(code_value)), field(std::move(field_value)) {}
};
void require(bool condition, const std::string &code, const std::string &message,
             const std::string &field = "", int status = 422);
int64_t parse_time(const std::string &text);
std::string format_time(int64_t seconds);
int day_of_year(const std::string &text);
std::string digest(const std::string &bytes);
std::string identifier();
void check_id(const std::string &value, const std::string &field);
Json read_json(const fs::path &path);
void write_json(const fs::path &path, const Json &value);
void write_text(const fs::path &path, const std::string &value);
fs::path safe_path(const fs::path &root, const fs::path &value);
std::vector<std::vector<std::string>> parse_csv(const std::string &bytes);
std::string read_table_csv(const fs::path &root, const std::string &location, Json &source);
std::vector<std::vector<std::string>> read_static_table(const fs::path &root,
    const std::string &location, Json &source, std::string &bytes);

struct Dataset {
    int64_t step_seconds = day_seconds;
    std::vector<int64_t> times;
    std::vector<std::string> labels;
    std::map<std::string, std::vector<double>> values;
    Json sources = Json::array();
    std::map<std::string, std::string> downloads;
};
Dataset load_dataset(const Json &request, bool training, const fs::path &root, const Json &table_configuration,
    int64_t step_seconds = day_seconds);
void prepare_pet(Dataset &data, const Json &configuration, std::string &source);
Json dataset_snapshot(const Dataset &data);
void archive_dataset(const fs::path &directory, const Dataset &data);
Json metric_values(const std::vector<double> &observed, const std::vector<double> &simulated);
std::vector<double> run_core(const Dataset &data, size_t begin, size_t end,
    const std::vector<double> &parameters, double area, const std::vector<double> &initial,
    std::vector<double> &final_state, bool native_hourly = false);
size_t boundary(const Dataset &data, int64_t time);
Json load_curve(const Json &configuration, const fs::path &root);
fs::path output_path(const fs::path &root, const Json &save, const std::string &field,
    const fs::path &fallback, const std::string &run_id);
Json reservoir_run(const Dataset &data, const std::vector<double> &outputs, size_t run_begin,
    size_t begin, size_t end, const Json &reservoir, double initial_level, const fs::path &output_path_value);
Json response_series(const Dataset &data, const std::vector<double> &outputs, size_t run_begin,
    size_t begin, size_t end, const Json &reservoir_result);
bool compatible_implementation(const Json &model);
bool compatible_hourly_implementation(const std::string &implementation);
Json model_table_configuration(const Json &model);
std::string inflow_csv(const Dataset &data, const std::vector<double> &outputs, size_t run_begin, size_t begin, size_t end);
Json state_package(const std::string &model_id, const Json &model, int64_t time,
    const std::vector<double> &state, const Json &reservoir_result);

class Workflow {
    fs::path root;
    Json configuration;
    Json train(const Json &request, const std::string &run_id);
    Json simulate(const Json &request, const std::string &run_id);
    Json simulate_dispatch(const Json &request, const std::string &run_id);
    Json simulate_hourly(const Json &request, const std::string &run_id);
    Json train_hourly(const Json &request, const std::string &run_id);
    Json simulate_fitted_hourly(const Json &request, const std::string &run_id, const Json &model);
public:
    Workflow(fs::path data_root, const fs::path &config_path);
    Json execute(const std::string &route, const Json &request, const std::string &run_id);
};
}
