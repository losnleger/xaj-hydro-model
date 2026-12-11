#include "service.hpp"
#include <archive.h>
#include <archive_entry.h>
#include <curl/curl.h>
#include <openssl/evp.h>
#include <pugixml.hpp>
#include <xls.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <regex>
#include <set>
#include <sstream>

namespace hydro {
void require(bool condition, const std::string &code, const std::string &message,
             const std::string &field, int status) {
    if (!condition) throw Failure(status, code, message, field);
}

int64_t parse_time(const std::string &text) {
    static const std::regex pattern(R"(^([0-9]{4})-([0-9]{2})-([0-9]{2})T([0-9]{2}):([0-9]{2}):([0-9]{2})(Z|[+-][0-9]{2}:[0-9]{2})$)");
    std::smatch parts;
    require(std::regex_match(text, parts, pattern), "INVALID_TIME", "Expected ISO8601 with seconds and explicit timezone: " + text);
    std::tm value{};
    value.tm_year = std::stoi(parts[1]) - 1900;
    value.tm_mon = std::stoi(parts[2]) - 1;
    value.tm_mday = std::stoi(parts[3]);
    value.tm_hour = std::stoi(parts[4]);
    value.tm_min = std::stoi(parts[5]);
    value.tm_sec = std::stoi(parts[6]);
    require(value.tm_year >= 0 && value.tm_year <= 299 && value.tm_mon >= 0 && value.tm_mon < 12 &&
        value.tm_mday >= 1 && value.tm_mday <= 31 && value.tm_hour < 24 && value.tm_min < 60 && value.tm_sec < 60,
        "INVALID_TIME", "Date outside supported range 1900..2199 or invalid clock");
    auto original = value;
#ifdef _WIN32
    auto epoch = _mkgmtime(&value);
#else
    auto epoch = timegm(&value);
#endif
    require(value.tm_year == original.tm_year && value.tm_mon == original.tm_mon && value.tm_mday == original.tm_mday,
        "INVALID_TIME", "Invalid calendar date: " + text);
    std::string zone = parts[7];
    int offset = 0;
    if (zone != "Z") {
        int hours = std::stoi(zone.substr(1, 2));
        int minutes = std::stoi(zone.substr(4, 2));
        require(hours <= 14 && minutes < 60 && (hours < 14 || minutes == 0), "INVALID_TIME", "Invalid timezone offset");
        offset = (hours * 60 + minutes) * 60 * (zone[0] == '+' ? 1 : -1);
    }
    return static_cast<int64_t>(epoch) - offset;
}

std::string format_time(int64_t seconds) {
    std::time_t epoch = static_cast<std::time_t>(seconds);
    std::tm value{};
#ifdef _WIN32
    gmtime_s(&value, &epoch);
#else
    gmtime_r(&epoch, &value);
#endif
    std::ostringstream output;
    output << std::put_time(&value, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}

int day_of_year(const std::string &text) {
    auto seconds = parse_time(text.substr(0, 10) + "T00:00:00Z");
    auto year_start = parse_time(text.substr(0, 4) + "-01-01T00:00:00Z");
    return static_cast<int>((seconds - year_start) / day_seconds) + 1;
}

std::string digest(const std::string &bytes) {
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    require(EVP_Digest(bytes.data(), bytes.size(), hash, &length, EVP_sha256(), nullptr) == 1,
        "HASH_FAILED", "SHA256 failed", "", 500);
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < length; ++index) output << std::setw(2) << static_cast<unsigned int>(hash[index]);
    return output.str();
}

std::string identifier() {
    static std::atomic<uint64_t> sequence{0};
    auto ticks = std::chrono::system_clock::now().time_since_epoch().count();
    return "run_" + std::to_string(ticks) + "_" + std::to_string(++sequence);
}

void check_id(const std::string &value, const std::string &field) {
    require(std::regex_match(value, std::regex("[A-Za-z0-9][A-Za-z0-9_-]{0,63}")),
        "INVALID_ID", "Expected 1..64 ASCII letters, digits, underscore or hyphen", field, 400);
}

Json read_json(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "NOT_FOUND", "JSON file not found", path.string(), 404);
    return Json::parse(input);
}

void write_text(const fs::path &path, const std::string &value) {
    require(!fs::exists(path), "OUTPUT_EXISTS", "Refusing to overwrite existing output", path.string(), 409);
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output << value;
    output.close();
}

void write_json(const fs::path &path, const Json &value) { write_text(path, value.dump(2) + "\n"); }

fs::path safe_path(const fs::path &root, const fs::path &value) {
    auto target = fs::weakly_canonical(value.is_absolute() ? value : root / value);
    auto base = fs::weakly_canonical(root);
    auto target_part = target.begin();
    for (auto base_part = base.begin(); base_part != base.end(); ++base_part, ++target_part)
        require(target_part != target.end() && *target_part == *base_part, "PATH_OUTSIDE_ROOT", "Path must stay inside data_root", "path");
    require(target != base, "INVALID_PATH", "Path cannot be data_root itself", "path");
    return target;
}

std::vector<std::vector<std::string>> parse_csv(const std::string &bytes) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string cell;
    bool quoted = false;
    size_t start = bytes.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
    for (size_t index = start; index < bytes.size(); ++index) {
        char character = bytes[index];
        if (character == '"') {
            if (quoted && index + 1 < bytes.size() && bytes[index + 1] == '"') { cell += '"'; ++index; }
            else { require(quoted || cell.empty(), "INVALID_CSV", "Quote in unquoted cell"); quoted = !quoted; }
        } else if (character == ',' && !quoted) { row.push_back(cell); cell.clear(); }
        else if ((character == '\r' || character == '\n') && !quoted) {
            if (character == '\r' && index + 1 < bytes.size() && bytes[index + 1] == '\n') ++index;
            row.push_back(cell); cell.clear();
            if (row.size() > 1 || !row.front().empty()) rows.push_back(row);
            row.clear();
        } else cell += character;
    }
    require(!quoted, "INVALID_CSV", "Unclosed quoted cell");
    if (!cell.empty() || !row.empty()) { row.push_back(cell); rows.push_back(row); }
    return rows;
}

static size_t receive_bytes(char *data, size_t size, size_t count, void *context) {
    size_t length = size * count;
    auto &bytes = *static_cast<std::string *>(context);
    if (length > 32 * 1024 * 1024 || bytes.size() + length > 32 * 1024 * 1024) return 0;
    try { bytes.append(data, length); return length; } catch (...) { return 0; }
}

static std::string download(const std::string &url) {
    require(url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0, "INVALID_URL", "Only HTTP(S) table URLs are supported");
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    require(client != nullptr, "DOWNLOAD_FAILED", "Cannot create HTTP client", "dataset", 502);
    std::string bytes;
    curl_easy_setopt(client.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(client.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(client.get(), CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(client.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(client.get(), CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(client.get(), CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(client.get(), CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(client.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(client.get(), CURLOPT_WRITEFUNCTION, receive_bytes);
    curl_easy_setopt(client.get(), CURLOPT_WRITEDATA, &bytes);
    auto status = curl_easy_perform(client.get());
    long response = 0;
    curl_easy_getinfo(client.get(), CURLINFO_RESPONSE_CODE, &response);
    require(status == CURLE_OK, status == CURLE_OPERATION_TIMEDOUT ? "DOWNLOAD_TIMEOUT" : "DOWNLOAD_FAILED",
        curl_easy_strerror(status), "dataset", status == CURLE_OPERATION_TIMEDOUT ? 504 : 502);
    require(response >= 200 && response < 300, "DOWNLOAD_FAILED", "Upstream HTTP status " + std::to_string(response), "dataset", 502);
    return bytes;
}

static std::string xml_text(const pugi::xml_node &node) {
    std::string result;
    for (auto child : node.children()) {
        if (std::string(child.name()) == "t") result += child.child_value();
        else result += xml_text(child);
    }
    return result;
}

static std::vector<std::vector<std::string>> read_xlsx(const std::string &bytes) {
    std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    archive_read_support_format_zip(reader.get());
    require(archive_read_open_memory(reader.get(), bytes.data(), bytes.size()) == ARCHIVE_OK, "INVALID_XLSX", "Invalid XLSX archive");
    std::map<std::string, std::string> entries;
    archive_entry *entry = nullptr;
    size_t total = 0;
    int next_status = ARCHIVE_OK;
    while ((next_status = archive_read_next_header(reader.get(), &entry)) == ARCHIVE_OK) {
        std::string name = archive_entry_pathname(entry);
        auto length = archive_entry_size(entry);
        require(length >= 0 && length <= 64 * 1024 * 1024 && total + length <= 64 * 1024 * 1024,
            "TABLE_TOO_LARGE", "Uncompressed XLSX exceeds 64 MiB");
        total += static_cast<size_t>(length);
        std::string content(static_cast<size_t>(length), '\0');
        size_t consumed = 0;
        while (consumed < content.size()) {
            auto received = archive_read_data(reader.get(), content.data() + consumed, content.size() - consumed);
            require(received > 0, "INVALID_XLSX", "Truncated XLSX member");
            consumed += static_cast<size_t>(received);
        }
        require(entries.emplace(name, std::move(content)).second, "INVALID_XLSX", "Duplicate archive member");
    }
    require(next_status == ARCHIVE_EOF, "INVALID_XLSX", "Corrupt XLSX archive");
    auto document = [&](const std::string &name, pugi::xml_document &target) {
        require(entries.count(name) != 0 && target.load_buffer(entries.at(name).data(), entries.at(name).size()),
            "INVALID_XLSX", "Missing or invalid XML member: " + name);
    };
    pugi::xml_document workbook, relations;
    document("xl/workbook.xml", workbook);
    document("xl/_rels/workbook.xml.rels", relations);
    auto first = workbook.child("workbook").child("sheets").child("sheet");
    require(first, "INVALID_XLSX", "No first worksheet");
    std::string relation_id = first.attribute("r:id").value();
    std::string target;
    for (auto relation : relations.child("Relationships").children("Relationship"))
        if (relation.attribute("Id").value() == relation_id) {
            require(std::string(relation.attribute("TargetMode").value()) != "External", "INVALID_XLSX", "External worksheet rejected");
            target = relation.attribute("Target").value();
        }
    require(!target.empty(), "INVALID_XLSX", "Worksheet relationship not found");
    std::string sheet_name = (target[0] == '/' ? fs::path(target.substr(1)) : fs::path("xl") / target).lexically_normal().generic_string();
    pugi::xml_document sheet;
    document(sheet_name, sheet);
    std::vector<std::string> strings;
    if (entries.count("xl/sharedStrings.xml")) {
        pugi::xml_document shared;
        document("xl/sharedStrings.xml", shared);
        for (auto item : shared.child("sst").children("si")) strings.push_back(xml_text(item));
    }
    std::vector<std::vector<std::string>> rows;
    for (auto row : sheet.child("worksheet").child("sheetData").children("row")) {
        std::vector<std::string> cells;
        for (auto cell : row.children("c")) {
            require(!cell.child("f"), "FORMULA_NOT_ALLOWED", "Export formula cells to verified values before upload");
            std::string reference = cell.attribute("r").value();
            size_t column = 0;
            for (char character : reference) {
                if (character < 'A' || character > 'Z') break;
                column = column * 26 + static_cast<size_t>(character - 'A' + 1);
            }
            require(column > 0 && column <= 64, "INVALID_XLSX", "Invalid cell reference or more than 64 columns");
            cells.resize(std::max(cells.size(), column));
            std::string type = cell.attribute("t").value();
            std::string value = cell.child_value("v");
            if (type == "s") {
                size_t index = static_cast<size_t>(std::stoul(value));
                require(index < strings.size(), "INVALID_XLSX", "Invalid shared string index");
                value = strings[index];
            } else if (type == "inlineStr") value = xml_text(cell.child("is"));
            else require(type.empty() || type == "n" || type == "str", "INVALID_XLSX", "Unsupported cell type");
            cells[column - 1] = value;
        }
        if (!cells.empty()) rows.push_back(std::move(cells));
        require(rows.size() <= 20001, "TABLE_TOO_LARGE", "At most 20000 daily records supported");
    }
    if (!rows.empty()) {
        size_t width = rows.front().size();
        for (auto &row : rows) {
            require(row.size() <= width, "INVALID_TABLE", "XLSX data exceeds header width");
            row.resize(width);
        }
    }
    return rows;
}

static std::vector<std::vector<std::string>> read_xls(const std::string &bytes) {
    xls::xls_error_t error = xls::LIBXLS_OK;
    std::unique_ptr<xls::xlsWorkBook, decltype(&xls::xls_close_WB)> workbook(
        xls::xls_open_buffer(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(), "UTF-8", &error), xls::xls_close_WB);
    require(workbook != nullptr, "INVALID_XLS", "Cannot parse XLS workbook");
    require(workbook->sheets.count > 0, "INVALID_XLS", "No worksheet");
    std::unique_ptr<xls::xlsWorkSheet, decltype(&xls::xls_close_WS)> sheet(xls::xls_getWorkSheet(workbook.get(), 0), xls::xls_close_WS);
    require(sheet != nullptr && xls::xls_parseWorkSheet(sheet.get()) == xls::LIBXLS_OK, "INVALID_XLS", "Cannot parse first worksheet");
    require(sheet->rows.lastrow < 20001 && sheet->rows.lastcol < 64, "TABLE_TOO_LARGE", "XLS exceeds row/column bounds");
    std::vector<std::vector<std::string>> rows;
    for (unsigned int row_index = 0; row_index <= sheet->rows.lastrow; ++row_index) {
        std::vector<std::string> cells;
        for (unsigned int column = 0; column <= sheet->rows.lastcol; ++column) {
            auto cell = xls::xls_cell(sheet.get(), row_index, column);
            std::string value;
            if (cell) {
                require(cell->id != XLS_RECORD_FORMULA && cell->id != XLS_RECORD_FORMULA_ALT,
                    "FORMULA_NOT_ALLOWED", "Export XLS formula cells to verified values before upload");
                if (cell->id == XLS_RECORD_NUMBER || cell->id == XLS_RECORD_RK || cell->id == XLS_RECORD_MULRK) {
                    std::ostringstream formatted;
                    formatted << std::setprecision(17) << cell->d;
                    value = formatted.str();
                } else if (cell->str) value = cell->str;
            }
            cells.push_back(value);
        }
        rows.push_back(std::move(cells));
    }
    return rows;
}

static fs::path local_input_path(const fs::path &root, std::string location) {
    require(!location.empty() && location.find('\0') == std::string::npos, "INVALID_PATH", "Empty or invalid input path", "dataset");
    require(location.find("://") == std::string::npos && location.rfind("\\\\", 0) != 0 && location.rfind("//", 0) != 0,
        "INVALID_PATH", "Use a local file path or HTTP(S) URL; UNC and other URI schemes are unsupported", "dataset");
#ifndef _WIN32
    if (location.size() >= 3 && std::isalpha(static_cast<unsigned char>(location[0])) && location[1] == ':' &&
        (location[2] == '\\' || location[2] == '/')) {
        std::ifstream release("/proc/sys/kernel/osrelease");
        std::string kernel;
        std::getline(release, kernel);
        std::transform(kernel.begin(), kernel.end(), kernel.begin(), [](unsigned char character) { return std::tolower(character); });
        require(kernel.find("microsoft") != std::string::npos, "INVALID_PATH", "Windows drive paths require Windows or WSL standard /mnt mounts", "dataset");
        std::replace(location.begin(), location.end(), '\\', '/');
        location = "/mnt/" + std::string(1, static_cast<char>(std::tolower(static_cast<unsigned char>(location[0])))) + location.substr(2);
    }
#endif
    return safe_path(root, fs::u8path(location));
}

static std::string read_local_table(const fs::path &path) {
    require(fs::exists(path), "INPUT_NOT_FOUND", "Input table does not exist", path.string(), 404);
    require(fs::is_regular_file(path), "INVALID_INPUT_FILE", "Input table must be a regular file", path.string());
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    require(input.good(), "INPUT_NOT_READABLE", "Cannot read input table", path.string());
    auto length = input.tellg();
    require(length >= 0 && length <= 32 * 1024 * 1024, "TABLE_TOO_LARGE", "Input table exceeds 32 MiB", path.string());
    std::string bytes(static_cast<size_t>(length), '\0');
    input.seekg(0);
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(input.good() && input.peek() == std::char_traits<char>::eof(), "INPUT_READ_FAILED", "Input table changed or could not be read completely", path.string());
    return bytes;
}

std::string read_table_csv(const fs::path &root, const std::string &location, Json &source) {
    bool remote = location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0;
    auto path = remote ? fs::path() : local_input_path(root, location);
    auto bytes = remote ? download(location) : read_local_table(path);
    require(bytes.find('\0') == std::string::npos, "UNSUPPORTED_TABLE", "Interval observations require CSV", "observation_intervals");
    source = {{"kind",remote ? "http_interval_csv" : "local_interval_csv"},{"sha256",digest(bytes)},{"bytes",bytes.size()}};
    source[remote ? "url" : "path"] = remote ? location : path.string();
    return bytes;
}

std::vector<std::vector<std::string>> read_static_table(const fs::path &root,
    const std::string &location, Json &source, std::string &bytes) {
    bool remote = location.rfind("http://",0) == 0 || location.rfind("https://",0) == 0;
    auto path = remote ? fs::path() : local_input_path(root,location);
    bytes = remote ? download(location) : read_local_table(path);
    source = {{"kind",remote ? "http_static_table" : "local_static_table"},
        {"sha256",digest(bytes)},{"bytes",bytes.size()}};
    source[remote ? "url" : "path"] = remote ? location : path.string();
    if (bytes.compare(0,2,"PK") == 0) return read_xlsx(bytes);
    if (bytes.compare(0,8,"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1") == 0) return read_xls(bytes);
    require(bytes.find('\0') == std::string::npos,"UNSUPPORTED_TABLE","Expected CSV, XLSX or XLS","reservoir",415);
    return parse_csv(bytes);
}

Dataset load_dataset(const Json &request, bool training, const fs::path &root, const Json &table_configuration, int64_t step_seconds) {
    require(request.is_object(), "INVALID_FIELD", "dataset must be object", "dataset", 400);
    Dataset result;
    require(step_seconds == day_seconds || step_seconds == 3600, "MODEL_TIME_STEP_MISMATCH", "Supported steps are d and h");
    result.step_seconds = step_seconds;
    std::vector<std::string> fields = {"precip_mm","pet_mm","temp_c","inflow_cms","outflow_cms","water_level_m"};
    require(request.contains("precip_mm"), "PRECIPITATION_REQUIRED", "precip_mm is required", "dataset.precip_mm", 400);
    require(request.contains("pet_mm") || request.contains("temp_c"), "PET_OR_TEMPERATURE_REQUIRED", "Supply pet_mm or temp_c", "dataset", 400);
    require(!training || request.contains("inflow_cms"), "INFLOW_REQUIRED", "Training needs observed inflow_cms", "dataset.inflow_cms", 400);
    std::map<std::string, std::vector<std::vector<std::string>>> tables;
    for (const auto &field : fields) {
        if (!request.contains(field)) continue;
        const auto &input = request.at(field);
        std::vector<std::string> labels;
        std::vector<double> values;
        if (input.is_array()) {
            require(request.contains("time") && request.at("time").is_array(), "TIME_AXIS_REQUIRED", "Arrays require dataset.time", "dataset.time", 400);
            labels = request.at("time").get<std::vector<std::string>>();
            for (const auto &value : input) {
                require(value.is_null() || value.is_number(), "INVALID_FIELD", "Expected number or null", "dataset." + field, 400);
                values.push_back(value.is_null() ? std::numeric_limits<double>::quiet_NaN() : value.get<double>());
            }
        } else {
            require(input.is_string(), "INVALID_FIELD", "Variable must be array, local table path or HTTP(S) URL", "dataset." + field, 400);
            std::string location = input.get<std::string>();
            bool remote = location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0;
            auto path = remote ? fs::path() : local_input_path(root, location);
            std::string key = remote ? location : path.generic_string();
            if (!tables.count(key)) {
                auto bytes = remote ? download(location) : read_local_table(path);
                Json source = {{"kind",remote ? "http_table" : "local_table"},{"sha256",digest(bytes)},{"bytes",bytes.size()}};
                source[remote ? "url" : "path"] = remote ? location : path.string();
                result.sources.push_back(source);
                result.downloads.emplace(digest(bytes), bytes);
                if (bytes.compare(0, 2, "PK") == 0) tables[key] = read_xlsx(bytes);
                else if (bytes.compare(0, 8, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1") == 0) tables[key] = read_xls(bytes);
                else {
                    require(bytes.find('\0') == std::string::npos, "UNSUPPORTED_TABLE", "Expected CSV, XLSX or XLS", "dataset", 415);
                    tables[key] = parse_csv(bytes);
                }
            }
            const auto &rows = tables.at(key);
            require(rows.size() >= 2 && rows.size() <= 20001, "INVALID_TABLE", "Table must contain header and 1..20000 records");
            auto header = rows.front();
            std::set<std::string> distinct(header.begin(), header.end());
            require(distinct.size() == header.size(), "INVALID_TABLE", "Duplicate header");
            auto find_column = [&](const std::string &name, const std::string &alias) {
                auto position = std::find(header.begin(), header.end(), name);
                if (position == header.end() && !alias.empty()) position = std::find(header.begin(), header.end(), alias);
                require(position != header.end(), "MISSING_COLUMN", "Expected standard column " + name, "dataset." + field);
                return static_cast<size_t>(position - header.begin());
            };
            auto aliases = table_configuration.value("value_columns", Json::object());
            auto time_column = find_column("time", table_configuration.value("time_column", ""));
            auto value_column = find_column(field, aliases.value(field, ""));
            for (size_t row_index = 1; row_index < rows.size(); ++row_index) {
                const auto &row = rows[row_index];
                require(row.size() == header.size(), "INVALID_TABLE", "Row width differs from header");
                std::string label = row[time_column];
                if (std::regex_match(label, std::regex("[0-9]{4}-[0-9]{2}-[0-9]{2}"))) {
                    require(table_configuration.value("date_only_calendar", "") == "calendar_day" &&
                        table_configuration.contains("date_only_timezone"), "TIME_AXIS_REQUIRED",
                        "Date-only tables require explicit calendar_day and timezone in forcing_table configuration", "dataset." + field);
                    label += "T00:00:00" + table_configuration.at("date_only_timezone").get<std::string>();
                }
                labels.push_back(label);
                if (row[value_column].empty() || row[value_column] == "null") values.push_back(std::numeric_limits<double>::quiet_NaN());
                else {
                    size_t consumed = 0;
                    double value;
                    try { value = std::stod(row[value_column], &consumed); }
                    catch (...) { throw Failure(422, "INVALID_NUMBER", "Invalid numeric table value", "dataset." + field); }
                    require(consumed == row[value_column].size() && std::isfinite(value), "INVALID_NUMBER", "Nonfinite or malformed number", "dataset." + field);
                    values.push_back(value);
                }
            }
        }
        require(!labels.empty() && labels.size() <= 20000 && labels.size() == values.size(), "TIME_AXIS_MISMATCH", "Time/value length mismatch", "dataset." + field);
        std::vector<int64_t> times;
        for (const auto &label : labels) times.push_back(parse_time(label));
        for (size_t index = 1; index < times.size(); ++index)
            require(times[index] - times[index - 1] == step_seconds, "TIME_AXIS_MISMATCH", "Expected strictly increasing fixed " + std::to_string(step_seconds) + "-second axis", "dataset." + field);
        if (result.times.empty()) { result.times = times; result.labels = labels; }
        else require(times == result.times, "TIME_AXIS_MISMATCH", "Variables must have identical time keys and coverage", "dataset." + field);
        for (double value : values) {
            if (field == "inflow_cms" || field == "water_level_m") continue;
            if (field != "pet_mm" && field != "temp_c")
                require(std::isfinite(value), "MISSING_DRIVER", "Missing forcing/boundary value", "dataset." + field);
            require(field == "temp_c" || !std::isfinite(value) || value >= 0, "NEGATIVE_DRIVER", "Driver cannot be negative", "dataset." + field);
        }
        result.values[field] = std::move(values);
    }
    if (!tables.empty()) result.sources.push_back({{"kind","table_mapping"},{"configuration",table_configuration}});
    result.sources.push_back({{"request_payload_sha256",digest(request.dump())},{"kind","request_payload"}});
    return result;
}

void prepare_pet(Dataset &data, const Json &configuration, std::string &source) {
    auto complete = [&](const std::string &field) {
        return data.values.count(field) && std::all_of(data.values.at(field).begin(), data.values.at(field).end(),
            [](double value) { return std::isfinite(value); });
    };
    if (complete("pet_mm")) { source = "provided_pet"; return; }
    require(data.step_seconds == day_seconds, "PET_REQUIRED", "Hourly adaptation requires complete hourly PET; daily Oudin cannot be evaluated per hour", "dataset.pet_mm");
    require(configuration.value("pet_method", "provided_or_oudin") != "provided_only", "PET_REQUIRED", "This basin is configured for complete provided PET only", "dataset.pet_mm");
    require(complete("temp_c"), "MISSING_DRIVER", "Supply complete PET or a complete temperature column; no per-record source switching", "dataset");
    require(configuration.contains("calendar_utc_offset_minutes"), "CALENDAR_CONFIGURATION_REQUIRED", "Oudin requires a frozen local calendar offset");
    int offset = configuration.at("calendar_utc_offset_minutes");
    require(offset >= -720 && offset <= 840, "INVALID_CONFIGURATION", "Invalid fixed calendar UTC offset");
    source = "oudin_fao_daily_adaptation";
    auto &pet = data.values["pet_mm"];
    pet.clear();
    const auto &temperatures = data.values.at("temp_c");
    for (size_t index = 0; index < temperatures.size(); ++index) {
        double output[2];
        char error[512]{};
        auto status = gh_oudin_daily(day_of_year(format_time(data.times[index] + offset * 60)), configuration.at("latitude_deg").get<double>(),
            temperatures[index], configuration.at("latent_heat_mj_kg").get<double>(), output, error, sizeof(error));
        require(status == GH_OK, "PET_FAILED", error, "dataset.temp_c");
        pet.push_back(output[1]);
    }
}

Json dataset_snapshot(const Dataset &data) {
    Json snapshot = {{"time",Json::array()}};
    for (int64_t time : data.times) snapshot["time"].push_back(format_time(time));
    for (const auto &column : data.values) {
        snapshot[column.first] = Json::array();
        for (double value : column.second)
            snapshot[column.first].push_back(std::isfinite(value) ? Json(value) : Json(nullptr));
    }
    return snapshot;
}

void archive_dataset(const fs::path &directory, const Dataset &data) {
    write_json(directory / "normalized_dataset.json",dataset_snapshot(data));
    for (const auto &downloaded : data.downloads)
        write_text(directory / "downloaded_inputs" / (downloaded.first + ".bin"),downloaded.second);
}

Json metric_values(const std::vector<double> &observed, const std::vector<double> &simulated) {
    double output[GH_METRIC_COUNT];
    int32_t mask = 0;
    char error[512]{};
    require(observed.size() == simulated.size(), "METRIC_SIZE", "Metric pair length mismatch");
    auto status = gh_metrics(observed.size(), observed.data(), simulated.data(), output, &mask, error, sizeof(error));
    require(status == GH_OK, "METRIC_FAILED", error);
    const std::vector<std::string> names = {"NSE","KGE2009","RMSE","MAE","PBIAS","r","alpha","beta"};
    Json values = {{"count",observed.size()},{"undefined_reasons",Json::object()}};
    for (size_t index = 0; index < names.size(); ++index) {
        bool valid = (mask & (1 << index)) != 0 && std::isfinite(output[index]);
        values[names[index]] = valid ? Json(output[index]) : Json(nullptr);
        if (!valid) values["undefined_reasons"][names[index]] = "undefined for this observed/simulated variance or mean";
    }
    return values;
}
}
