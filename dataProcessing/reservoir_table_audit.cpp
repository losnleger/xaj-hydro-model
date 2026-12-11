#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

using Json = nlohmann::json;
namespace fs = std::filesystem;

static double numeric(const std::string &cell) {
    size_t consumed = 0;
    double value = std::stod(cell,&consumed);
    if (consumed != cell.size() || !std::isfinite(value)) throw std::runtime_error("Invalid finite numeric cell");
    return value;
}

static std::string hash(const std::string &bytes) {
    unsigned char output[EVP_MAX_MD_SIZE]; unsigned int count = 0;
    if (EVP_Digest(bytes.data(),bytes.size(),output,&count,EVP_sha256(),nullptr) != 1) throw std::runtime_error("SHA256 failed");
    std::ostringstream text; text << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < count; ++index) text << std::setw(2) << static_cast<unsigned int>(output[index]);
    return text.str();
}

int main(int argc, char **argv) {
    Json result = {{"professional_acceptance","pending"},{"purpose","standardized discharge table quality audit"}};
    try {
        if (argc != 3) throw std::runtime_error("Usage: reservoir_table_audit table.csv provenance.json; report is JSON on stdout");
        std::ifstream input(fs::u8path(argv[1]),std::ios::binary);
        if (!input) throw std::runtime_error("Cannot read table");
        std::ostringstream bytes; bytes << input.rdbuf();
        std::istringstream lines(bytes.str()); std::string line;
        std::getline(lines,line); if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line != "water_level_m,gate_opening_m,outflow_cms") throw std::runtime_error("Expected standardized three-column discharge CSV");
        std::map<std::pair<double,double>,Json> nodes;
        std::set<double> levels, openings;
        size_t missing = 0;
        while (std::getline(lines,line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            std::istringstream cells(line); std::string level_cell, opening_cell, flow_cell;
            if (!std::getline(cells,level_cell,',') || !std::getline(cells,opening_cell,',')) throw std::runtime_error("Invalid row");
            std::getline(cells,flow_cell);
            double level = numeric(level_cell), opening = numeric(opening_cell);
            if (opening < 0) throw std::runtime_error("Negative opening");
            Json flow = nullptr;
            if (flow_cell.empty() || flow_cell == "/" || flow_cell == "null") ++missing;
            else { flow = numeric(flow_cell); if (flow.get<double>() < 0) throw std::runtime_error("Negative discharge"); }
            if (!nodes.emplace(std::make_pair(level,opening),flow).second) throw std::runtime_error("Duplicate H/e node");
            levels.insert(level); openings.insert(opening);
        }
        if (levels.size() < 2 || openings.size() < 2) throw std::runtime_error("Need two-dimensional H/e axes");
        Json anomalies = Json::array();
        for (double opening : openings) {
            double previous = -1;
            for (double level : levels) {
                auto node = nodes.find({level,opening}); if (node == nodes.end() || node->second.is_null()) continue;
                double flow = node->second;
                if (flow < previous) anomalies.push_back({{"kind","decrease_with_water_level"},{"water_level_m",level},{"gate_opening_m",opening}});
                previous = flow;
            }
        }
        for (double level : levels) {
            double previous = -1;
            for (double opening : openings) {
                auto node = nodes.find({level,opening}); if (node == nodes.end() || node->second.is_null()) continue;
                double flow = node->second;
                if (flow < previous) anomalies.push_back({{"kind","decrease_with_opening"},{"water_level_m",level},{"gate_opening_m",opening}});
                previous = flow;
            }
        }
        std::ifstream manifest(fs::u8path(argv[2]));
        if (!manifest) throw std::runtime_error("Cannot read provenance JSON");
        Json provenance = Json::parse(manifest);
        for (const auto &field : {"source","water_level_datum","flow_unit","gate_ids","opening_mode","hydraulic_condition","approval_status"})
            if (!provenance.contains(field) || provenance.at(field).is_null()) anomalies.push_back({{"kind","unresolved_provenance"},{"field",field}});
        result["table_sha256"] = hash(bytes.str()); result["provenance"] = provenance;
        result["rows"] = nodes.size(); result["missing_explicit"] = missing;
        result["missing_implicit"] = levels.size()*openings.size()-nodes.size();
        result["level_range_m"] = {*levels.begin(),*levels.rbegin()};
        result["opening_range_m"] = {*openings.begin(),*openings.rbegin()};
        result["anomalies"] = anomalies; result["status"] = anomalies.empty() ? "quality_checks_passed" : "review_required";
        std::cout << result.dump(2) << '\n';
        return anomalies.empty() ? 0 : 2;
    } catch (const std::exception &error) {
        result["status"] = "failed"; result["error"] = error.what(); std::cout << result.dump(2) << '\n'; return 1;
    }
}
