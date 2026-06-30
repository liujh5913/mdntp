/**
 * @file config.h
 * @brief MDNTP 配置文件管理模块
 */

#ifndef MDNTP_CONFIG_H
#define MDNTP_CONFIG_H

#include <string>
#include <vector>
#include <cstdint>

namespace mdntp {

struct Config {
    std::vector<std::string> servers;
    int sync_interval;
    double step_threshold;
    double microstep_threshold;
    double sync_threshold;
    double calibration_offset_ms;
    int log_level;
    std::string log_dir;
    int log_keep_days;

    Config();
};

class ConfigManager {
public:
    static bool LoadFromFile(const std::string& path, Config& config);
    static bool SaveToFile(const std::string& path, const Config& config);
    static std::string GetDefaultConfigPath();
    static bool EnsureDefaultConfig();
};

} // namespace mdntp

#endif // MDNTP_CONFIG_H