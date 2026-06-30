/**
 * @file logger.h
 * @brief MDNTP 日志系统模块
 */

#ifndef MDNTP_LOGGER_H
#define MDNTP_LOGGER_H

#include <string>
#include <cstdint>

namespace mdntp {

enum class LogLevel {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warning = 3,
    Error = 4,
    Critical = 5
};

class Logger {
public:
    static void Initialize(const std::string& log_dir, int log_level, int keep_days = 30);
    static void Cleanup();

    static void Trace(const std::string& message);
    static void Debug(const std::string& message);
    static void Info(const std::string& message);
    static void Warning(const std::string& message);
    static void Error(const std::string& message);
    static void Critical(const std::string& message);

private:
    static void WriteLog(LogLevel level, const std::string& message);
    static void RotateLogs();
    static void CleanupOldLogs();
};

} // namespace mdntp

#endif // MDNTP_LOGGER_H