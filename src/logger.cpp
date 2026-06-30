/**
 * @file logger.cpp
 * @brief MDNTP 日志系统模块实现
 */

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include "logger.h"
#include <fstream>
#include <sstream>
#include <iomanip>
#include <mutex>
#include <string>
#include <algorithm>

namespace mdntp {

namespace {
    std::string g_log_dir;
    int g_log_level = 2;
    int g_keep_days = 30;
    std::mutex g_log_mutex;
}

void Logger::Initialize(const std::string& log_dir, int log_level, int keep_days) {
    g_log_dir = log_dir;
    g_log_level = log_level;
    g_keep_days = keep_days;

    CreateDirectoryA(log_dir.c_str(), nullptr);
    RotateLogs();
    CleanupOldLogs();
}

void Logger::Cleanup() {
}

void Logger::RotateLogs() {
    SYSTEMTIME st;
    GetLocalTime(&st);

    char date_str[32];
    snprintf(date_str, sizeof(date_str), "%04d-%02d-%02d",
             st.wYear, st.wMonth, st.wDay);

    std::string current_log = g_log_dir + "\\mdntp.log";
    std::string rotated_log = g_log_dir + "\\mdntp_" + date_str + ".log";

    std::lock_guard<std::mutex> lock(g_log_mutex);

    HANDLE hCurrent = CreateFileA(current_log.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hCurrent != INVALID_HANDLE_VALUE) {
        CloseHandle(hCurrent);
        MoveFileA(current_log.c_str(), rotated_log.c_str());
    }
}

void Logger::CleanupOldLogs() {
    WIN32_FIND_DATAA findData;
    std::string search_pattern = g_log_dir + "\\mdntp_*.log";
    HANDLE hFind = FindFirstFileA(search_pattern.c_str(), &findData);

    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }

    FILETIME now;
    GetSystemTimeAsFileTime(&now);

    int64_t threshold = g_keep_days * 24LL * 60 * 60 * 10000000LL;
    int64_t now_int = ((int64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;

    do {
        if (!(findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            std::string filename = findData.cFileName;
            if (filename.find("mdntp_") == 0 && filename.find(".log") != std::string::npos) {
                int64_t file_time_int = ((int64_t)findData.ftLastWriteTime.dwHighDateTime << 32) | 
                                        findData.ftLastWriteTime.dwLowDateTime;

                if (now_int - file_time_int > threshold) {
                    std::string full_path = g_log_dir + "\\" + filename;
                    DeleteFileA(full_path.c_str());
                }
            }
        }
    } while (FindNextFileA(hFind, &findData));

    FindClose(hFind);
}

void Logger::WriteLog(LogLevel level, const std::string& message) {
    if (static_cast<int>(level) < g_log_level) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_log_mutex);

    SYSTEMTIME st;
    GetLocalTime(&st);

    char timestamp[64];
    snprintf(timestamp, sizeof(timestamp), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
             st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    const char* level_str = "";
    switch (level) {
        case LogLevel::Trace: level_str = "[TRACE]"; break;
        case LogLevel::Debug: level_str = "[DEBUG]"; break;
        case LogLevel::Info: level_str = "[INFO] "; break;
        case LogLevel::Warning: level_str = "[WARN] "; break;
        case LogLevel::Error: level_str = "[ERROR]"; break;
        case LogLevel::Critical: level_str = "[CRIT] "; break;
    }

    char date_str[32];
    snprintf(date_str, sizeof(date_str), "%04d-%02d-%02d",
             st.wYear, st.wMonth, st.wDay);

    std::string log_path = g_log_dir + "\\mdntp_" + date_str + ".log";

    std::ofstream ofs(log_path, std::ios::app);
    if (ofs) {
        ofs << timestamp << " " << level_str << " " << message << "\n";
    }
}

void Logger::Trace(const std::string& message) {
    WriteLog(LogLevel::Trace, message);
}

void Logger::Debug(const std::string& message) {
    WriteLog(LogLevel::Debug, message);
}

void Logger::Info(const std::string& message) {
    WriteLog(LogLevel::Info, message);
}

void Logger::Warning(const std::string& message) {
    WriteLog(LogLevel::Warning, message);
}

void Logger::Error(const std::string& message) {
    WriteLog(LogLevel::Error, message);
}

void Logger::Critical(const std::string& message) {
    WriteLog(LogLevel::Critical, message);
}

} // namespace mdntp