/**
 * @file config.cpp
 * @brief MDNTP 配置文件管理模块实现
 */

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include "config.h"
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cctype>

namespace mdntp {

Config::Config()
    : sync_interval(64),
      step_threshold(0.128),
      microstep_threshold(0.001),
      sync_threshold(0.0001),
      calibration_offset_ms(0.0),
      log_level(2),
      log_dir("C:\\ProgramData\\MDNTP\\logs"),
      log_keep_days(30)
{
    servers = {
        "ntp1.neu.edu.cn",
        "ntp.bupt.edu.cn",
        "ntp4.tencent.com",
        "time.nju.edu.cn"
    };
}

std::string ConfigManager::GetDefaultConfigPath() {
    return "C:\\ProgramData\\MDNTP\\config.json";
}

bool ConfigManager::EnsureDefaultConfig() {
    std::string path = GetDefaultConfigPath();
    
    CreateDirectoryA("C:\\ProgramData\\MDNTP", nullptr);

    std::ifstream ifs(path);
    if (ifs.good()) {
        return true;
    }

    Config config;
    return SaveToFile(path, config);
}

bool ConfigManager::LoadFromFile(const std::string& path, Config& config) {
    std::ifstream ifs(path);
    if (!ifs) {
        return false;
    }

    std::string content((std::istreambuf_iterator<char>(ifs)),
                       std::istreambuf_iterator<char>());

    Config new_config;

    auto find_json_array = [&](const std::string& key) -> std::vector<std::string> {
        std::vector<std::string> result;
        size_t pos = content.find("\"" + key + "\"");
        if (pos == std::string::npos) return result;

        pos = content.find("[", pos);
        if (pos == std::string::npos) return result;

        size_t end = content.find("]", pos);
        if (end == std::string::npos) return result;

        std::string arr_str = content.substr(pos + 1, end - pos - 1);
        size_t idx = 0;
        while (idx < arr_str.size()) {
            size_t quote_start = arr_str.find("\"", idx);
            if (quote_start == std::string::npos) break;
            size_t quote_end = arr_str.find("\"", quote_start + 1);
            if (quote_end == std::string::npos) break;
            result.push_back(arr_str.substr(quote_start + 1, quote_end - quote_start - 1));
            idx = quote_end + 1;
        }
        return result;
    };

    auto find_json_number = [&](const std::string& key, double default_val) -> double {
        size_t pos = content.find("\"" + key + "\"");
        if (pos == std::string::npos) return default_val;

        pos = content.find(":", pos);
        if (pos == std::string::npos) return default_val;
        pos++;

        while (pos < content.size() && (isspace(content[pos]) || content[pos] == ',')) pos++;

        size_t num_end = pos;
        while (num_end < content.size() && 
               (isdigit(content[num_end]) || content[num_end] == '.' || 
                content[num_end] == '-' || content[num_end] == 'e' || content[num_end] == 'E')) {
            num_end++;
        }

        try {
            return std::stod(content.substr(pos, num_end - pos));
        } catch (...) {
            return default_val;
        }
    };

    auto find_json_string = [&](const std::string& key, const std::string& default_val) -> std::string {
        size_t pos = content.find("\"" + key + "\"");
        if (pos == std::string::npos) return default_val;

        pos = content.find(":", pos);
        if (pos == std::string::npos) return default_val;
        pos++;

        size_t quote_start = content.find("\"", pos);
        if (quote_start == std::string::npos) return default_val;
        size_t quote_end = content.find("\"", quote_start + 1);
        if (quote_end == std::string::npos) return default_val;

        return content.substr(quote_start + 1, quote_end - quote_start - 1);
    };

    std::vector<std::string> servers = find_json_array("servers");
    if (!servers.empty()) {
        new_config.servers = servers;
    }

    new_config.sync_interval = static_cast<int>(find_json_number("sync_interval", new_config.sync_interval));
    new_config.step_threshold = find_json_number("step_threshold", new_config.step_threshold);
    new_config.microstep_threshold = find_json_number("microstep_threshold", new_config.microstep_threshold);
    new_config.sync_threshold = find_json_number("sync_threshold", new_config.sync_threshold);
    new_config.calibration_offset_ms = find_json_number("calibration_offset_ms", new_config.calibration_offset_ms);
    new_config.log_level = static_cast<int>(find_json_number("log_level", new_config.log_level));
    new_config.log_dir = find_json_string("log_dir", new_config.log_dir);
    new_config.log_keep_days = static_cast<int>(find_json_number("log_keep_days", new_config.log_keep_days));

    config = new_config;
    return true;
}

bool ConfigManager::SaveToFile(const std::string& path, const Config& config) {
    std::ofstream ofs(path);
    if (!ofs) {
        return false;
    }

    ofs << "{\n";
    ofs << "  \"servers\": [";
    for (size_t i = 0; i < config.servers.size(); ++i) {
        if (i > 0) ofs << ",";
        ofs << "\n    \"" << config.servers[i] << "\"";
    }
    ofs << "\n  ],\n";
    ofs << "  \"sync_interval\": " << config.sync_interval << ",\n";
    ofs << "  \"step_threshold\": " << config.step_threshold << ",\n";
    ofs << "  \"microstep_threshold\": " << config.microstep_threshold << ",\n";
    ofs << "  \"sync_threshold\": " << config.sync_threshold << ",\n";
    ofs << "  \"calibration_offset_ms\": " << config.calibration_offset_ms << ",\n";
    ofs << "  \"log_level\": " << config.log_level << ",\n";
    ofs << "  \"log_dir\": \"" << config.log_dir << "\",\n";
    ofs << "  \"log_keep_days\": " << config.log_keep_days << "\n";
    ofs << "}\n";

    return ofs.good();
}

} // namespace mdntp