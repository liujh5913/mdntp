/**
 * @file mdntp_service.cpp
 * @brief MDNTP Windows 服务主程序
 *
 * 功能：
 *   - Windows Service 框架（继承 ServiceBase）
 *   - 开机自启
 *   - 后台静默运行
 *   - 命名管道 IPC 通信
 *   - 支持 --install / --uninstall 参数
 */

#define NOMINMAX
#define _WINSOCKAPI_
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <thread>
#include <atomic>
#include <mutex>
#include <future>

#include "ntp_client.h"
#include "clock_adjuster.h"
#include "source_manager.h"
#include "ipc_protocol.h"
#include "config.h"

using namespace mdntp;

// ============================================================================
// 服务常量
// ============================================================================

constexpr const wchar_t* kServiceName = L"MDNTP";
constexpr const wchar_t* kServiceDisplayName = L"MDNTP Time Synchronization Service";
constexpr const wchar_t* kServiceDescription = L"High-precision NTP time synchronization service for Windows";

// ============================================================================
// 全局变量
// ============================================================================

std::atomic<bool> g_service_running(false);
std::atomic<bool> g_sync_pending(false);
std::thread g_sync_thread;
std::mutex g_status_mutex;

ClockStatusInfo g_clock_status;
std::vector<SourceInfo> g_sources_info;

std::atomic<uint64_t> g_uptime_start(0);
std::atomic<int64_t> g_sync_count(0);

// ============================================================================
// 配置
// ============================================================================

std::vector<std::string> g_ntp_servers = {
    "ntp1.neu.edu.cn",
    "ntp.bupt.edu.cn",
    "ntp4.tencent.com",
    "time.nju.edu.cn"
};

int g_sync_interval = 64; // 秒
double g_step_threshold = 0.128; // 秒
double g_sync_threshold = 0.0001; // 秒（100μs）
double g_calibration_offset_ms = 0.0; // 校准偏移（毫秒）

// 每个源的可达性寄存器（8位）
std::vector<uint8_t> g_source_reach;
// 每个源的轮询间隔（秒）
std::vector<int> g_source_poll;
// 每个源的上次偏移值（毫秒），用于显示变化
std::vector<double> g_source_prev_offset;
// 每个源的上次响应时间戳（系统启动以来的秒数），用于计算 LastRx
std::vector<int64_t> g_source_last_rx_timestamp;

// 计算轮询间隔（根据 jitter 动态调整）
// jitter > 5ms → 缩短轮询（网络差，需要更频繁采样）
// jitter > 2ms → 正常轮询
// jitter < 2ms → 延长轮询（网络好，可以减少查询频率）
int CalculatePollInterval(double jitter_seconds) {
    double jitter_ms = jitter_seconds * 1000.0;
    if (jitter_ms > 5.0) {
        return 32;  // 网络差，缩短轮询
    } else if (jitter_ms > 2.0) {
        return 64;  // 正常轮询
    } else {
        return 128; // 网络好，延长轮询
    }
}

// ============================================================================
// 表格输出工具
// ============================================================================

static std::string PadRight(const std::string& str, int width) {
    if (static_cast<int>(str.size()) >= width) return str;
    return str + std::string(width - str.size(), ' ');
}

static std::string PadLeft(const std::string& str, int width) {
    if (static_cast<int>(str.size()) >= width) return str;
    return std::string(width - str.size(), ' ') + str;
}

static std::string PadCenter(const std::string& str, int width) {
    if (static_cast<int>(str.size()) >= width) return str;
    int pad_left = (width - static_cast<int>(str.size())) / 2;
    int pad_right = width - static_cast<int>(str.size()) - pad_left;
    return std::string(pad_left, ' ') + str + std::string(pad_right, ' ');
}

static std::string FormatDouble(double val, int decimals) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(decimals) << val;
    return oss.str();
}

static std::string FormatOffset(double offset_ms) {
    std::string sign = (offset_ms >= 0) ? "+" : "-";
    double abs_val = std::abs(offset_ms);
    return sign + FormatDouble(abs_val, 3) + "ms";
}

static void PrintSourcesTable(const std::vector<SourceInfo>& sources) {
    const int W_MS = 3;
    const int W_HOST = 28;
    const int W_STRATUM = 9;
    const int W_POLL = 13;
    const int W_REACH = 6;
    const int W_LASTRX = 8;
    const int W_OFFSET = 20;
    const int W_JITTER = 11;
    const int W_ROOTDIST = 10;

    int total = W_MS + W_HOST + W_STRATUM + W_POLL + W_REACH + W_LASTRX + W_OFFSET + W_JITTER + W_ROOTDIST;
    std::string sep(total, '=');
    std::string sep2(total, '-');

    std::cout << sep << "\n";
    std::cout << std::left << std::setw(W_MS + W_HOST) << "MS Name/IP address"
              << std::right << std::setw(W_STRATUM) << "Stratum"
              << std::right << std::setw(W_POLL) << "Poll"
              << std::right << std::setw(W_REACH) << "Reach"
              << std::right << std::setw(W_LASTRX) << "LastRx"
              << std::right << std::setw(W_OFFSET) << "Offset[Last]"
              << std::right << std::setw(W_JITTER) << "Jitter"
              << std::right << std::setw(W_ROOTDIST) << "RootDist"
              << "\n";
    std::cout << sep2 << "\n";

    for (const auto& s : sources) {
        std::string ms = "^ ";
        if (s.status == "Selection") ms = "^*";
        else if (s.status == "Candidate") ms = "^+";
        else if (s.status == "FalseTicker") ms = "^-";
        else if (s.status == "Unreachable") ms = "^?";

        std::string poll_display;
        if (s.poll_interval > 0) {
            int poll_exp = static_cast<int>(std::log2(static_cast<double>(s.poll_interval)));
            poll_display = "2^" + std::to_string(poll_exp) + "[" + std::to_string(s.poll_interval) + "s]";
        } else {
            poll_display = "0";
        }

        std::string reach_str;
        if (s.reach > 0) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%o", s.reach);
            reach_str = buf;
        } else {
            reach_str = "0";
        }

        std::string last_rx_display;
        if (s.last_rx_seconds > 0) {
            last_rx_display = std::to_string(static_cast<int>(s.last_rx_seconds)) + "s";
        } else {
            last_rx_display = "0s";
        }

        std::string offset_display;
        if (s.offset_ms != 0.0) {
            std::ostringstream oss;
            if (s.offset_ms >= 0) oss << "+";
            oss << FormatDouble(s.offset_ms, 3) << "ms";
            if (s.prev_offset_ms != 0.0) {
                oss << "[";
                if (s.prev_offset_ms >= 0) oss << "+";
                oss << FormatDouble(s.prev_offset_ms, 3) << "ms]";
            }
            offset_display = oss.str();
        } else {
            offset_display = "0.000ms";
        }

        std::string root_dist_display;
        if (s.root_distance_ms > 0) {
            root_dist_display = FormatDouble(s.root_distance_ms, 0) + "ms";
        } else {
            root_dist_display = "0ms";
        }

        std::cout << std::left << std::setw(W_MS) << ms
                  << std::left << std::setw(W_HOST) << s.hostname
                  << std::right << std::setw(W_STRATUM) << static_cast<int>(s.stratum)
                  << std::right << std::setw(W_POLL) << poll_display
                  << std::right << std::setw(W_REACH) << reach_str
                  << std::right << std::setw(W_LASTRX) << last_rx_display
                  << std::right << std::setw(W_OFFSET) << offset_display
                  << std::right << std::setw(W_JITTER) << (FormatDouble(s.jitter_ms, 3) + "ms")
                  << std::right << std::setw(W_ROOTDIST) << root_dist_display
                  << "\n";
    }

    std::cout << sep << "\n";
    std::cout << "\n图例: ^* 主源   ^+ 候选源   ^- 假频差   ^? 不可达\n";
    std::cout << "      Poll: 轮询指数 (2^指数[实际秒数])\n";
    std::cout << "      Reach: 可达性 (八进制，377 = 最近8次全部成功)\n";
    std::cout << "      LastRx: 末次响应时间 (秒)\n";
    std::cout << "      RootDist: 根距离/误差范围 (毫秒)\n";
}

static std::vector<SourceInfo> ParseSourcesJson(const std::string& json_str) {
    std::vector<SourceInfo> result;

    size_t pos = 0;
    while (pos < json_str.size()) {
        size_t obj_start = json_str.find("{", pos);
        if (obj_start == std::string::npos) break;

        size_t obj_end = obj_start + 1;
        int depth = 1;
        while (obj_end < json_str.size() && depth > 0) {
            if (json_str[obj_end] == '{') depth++;
            else if (json_str[obj_end] == '}') depth--;
            obj_end++;
        }

        std::string obj_str = json_str.substr(obj_start, obj_end - obj_start);

        SourceInfo info;
        info.stratum = 0;
        info.offset_ms = 0;
        info.prev_offset_ms = 0;
        info.delay_ms = 0;
        info.jitter_ms = 0;
        info.root_distance_ms = 0;
        info.score = 0;
        info.last_rx_seconds = 0;

        auto get_str_field = [&](const std::string& key) -> std::string {
            size_t p = obj_str.find("\"" + key + "\"");
            if (p == std::string::npos) return "";
            p = obj_str.find(":", p);
            if (p == std::string::npos) return "";
            p = obj_str.find("\"", p + 1);
            if (p == std::string::npos) return "";
            size_t end = obj_str.find("\"", p + 1);
            if (end == std::string::npos) return "";
            return obj_str.substr(p + 1, end - p - 1);
        };

        auto get_num_field = [&](const std::string& key) -> double {
            size_t p = obj_str.find("\"" + key + "\"");
            if (p == std::string::npos) return 0.0;
            p = obj_str.find(":", p);
            if (p == std::string::npos) return 0.0;
            p++;
            while (p < obj_str.size() && (isspace(obj_str[p]) || obj_str[p] == ',')) p++;
            size_t end = p;
            while (end < obj_str.size() && 
                   (isdigit(obj_str[end]) || obj_str[end] == '.' || 
                    obj_str[end] == '-' || obj_str[end] == 'e' || obj_str[end] == 'E')) {
                end++;
            }
            try {
                return std::stod(obj_str.substr(p, end - p));
            } catch (...) {
                return 0.0;
            }
        };

        info.hostname = get_str_field("hostname");
        info.status = get_str_field("status");
        info.stratum = static_cast<uint8_t>(get_num_field("stratum"));
        info.offset_ms = get_num_field("offset_ms");
        info.prev_offset_ms = get_num_field("prev_offset_ms");
        info.delay_ms = get_num_field("delay_ms");
        info.jitter_ms = get_num_field("jitter_ms");
        info.root_distance_ms = get_num_field("root_distance_ms");
        info.score = get_num_field("score");
        info.reach = static_cast<uint8_t>(get_num_field("reach"));
        info.poll_interval = static_cast<int>(get_num_field("poll"));
        info.last_rx_seconds = static_cast<int64_t>(get_num_field("last_rx"));

        result.push_back(info);
        pos = obj_end;
    }

    return result;
}

// ============================================================================
// 日志函数
// ============================================================================

void LogToFile(const std::string& message) {
    SYSTEMTIME st;
    GetLocalTime(&st);

    char timestamp[64];
    snprintf(timestamp, sizeof(timestamp), "%04d-%02d-%02d %02d:%02d:%02d",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    char date_str[32];
    snprintf(date_str, sizeof(date_str), "%04d-%02d-%02d",
             st.wYear, st.wMonth, st.wDay);

    std::ostringstream oss;
    oss << timestamp << " " << message << "\n";

    // 确保目录层级存在
    CreateDirectoryA("C:\\ProgramData\\MDNTP", nullptr);
    CreateDirectoryA("C:\\ProgramData\\MDNTP\\logs", nullptr);

    std::string log_path = "C:\\ProgramData\\MDNTP\\logs\\mdntp_" + std::string(date_str) + ".log";

    FILE* fp = fopen(log_path.c_str(), "a");
    if (fp) {
        fprintf(fp, "%s", oss.str().c_str());
        fclose(fp);
    }
}

void LogError(const std::string& message) {
    LogToFile("[ERROR] " + message);
}

void LogWarning(const std::string& message) {
    LogToFile("[WARN] " + message);
}

void LogInfo(const std::string& message) {
    LogToFile("[INFO] " + message);
}

// ============================================================================
// NTP 同步循环
// ============================================================================

void SynchronizationLoop() {
    LogInfo("Synchronization loop started");

    NTPClient client;
    if (client.Initialize() != NTPClient::Error::Success) {
        LogError("Failed to initialize NTP client");
        return;
    }

    ClockAdjuster adjuster;
    bool has_privilege = false;

    ClockError priv_err = adjuster.EnablePrivilege();
    if (priv_err == ClockError::Success) {
        has_privilege = true;
        LogInfo("System time privilege enabled");
    } else {
        LogError("Failed to enable system time privilege: " + adjuster.ErrorToString(priv_err) + 
                 ", last error: " + adjuster.GetLastErrorString());
        LogWarning("Will run in read-only mode - no time adjustments will be made");
    }

    while (g_service_running) {
        try {
            // 串行查询 NTP 服务器（每个源独立查询，独立更新状态）
            std::vector<ParallelQueryResult> query_results;
            query_results.reserve(g_ntp_servers.size());

            // 确保数组大小与服务器数量一致
            if (g_source_reach.size() != g_ntp_servers.size()) {
                g_source_reach.resize(g_ntp_servers.size(), 0);
            }
            if (g_source_poll.size() != g_ntp_servers.size()) {
                g_source_poll.resize(g_ntp_servers.size(), 64);
            }
            if (g_source_prev_offset.size() != g_ntp_servers.size()) {
                g_source_prev_offset.resize(g_ntp_servers.size(), 0.0);
            }
            if (g_source_last_rx_timestamp.size() != g_ntp_servers.size()) {
                g_source_last_rx_timestamp.resize(g_ntp_servers.size(), 0);
            }

            for (size_t idx = 0; idx < g_ntp_servers.size(); ++idx) {
                const std::string& server = g_ntp_servers[idx];
                
                ParallelQueryResult r;
                r.server = server;
                r.success = false;

                NTPMeasurement m;
                auto err = client.Query(server, kNtpDefaultPort, 3000, 2, m);

                if (err == NTPClient::Error::Success && m.is_valid) {
                    r.measurement = m;
                    r.success = true;
                }

                query_results.push_back(r);

                // 立即更新该源的 reach 和 last_rx（每个源独立更新）
                {
                    std::lock_guard<std::mutex> lock(g_status_mutex);
                    
                    uint64_t uptime_ms = GetTickCount64();
                    int64_t current_timestamp = static_cast<int64_t>(uptime_ms / 1000);

                    if (r.success) {
                        g_source_reach[idx] = static_cast<uint8_t>((g_source_reach[idx] << 1) & 0xFF);
                        g_source_reach[idx] |= 0x01;
                        g_source_last_rx_timestamp[idx] = current_timestamp;
                    } else {
                        g_source_reach[idx] = static_cast<uint8_t>((g_source_reach[idx] << 1) & 0xFF);
                    }
                }
            }

            // 获取中位数测量
            NTPMeasurement median;
            bool valid_measurement = false;

            {
                std::vector<NTPMeasurement> valid_measurements;
                for (const auto& r : query_results) {
                    if (r.success) {
                        valid_measurements.push_back(r.measurement);
                    }
                }

                if (!valid_measurements.empty()) {
                    std::sort(valid_measurements.begin(), valid_measurements.end(),
                              [](const NTPMeasurement& a, const NTPMeasurement& b) {
                                  return std::abs(a.offset_seconds) < std::abs(b.offset_seconds);
                              });
                    median = valid_measurements[valid_measurements.size() / 2];
                    valid_measurement = true;
                }
            }

            if (!valid_measurement) {
                LogWarning("No valid NTP measurements, retrying...");
                std::this_thread::sleep_for(std::chrono::seconds(g_sync_interval));
                continue;
            }

            // 更新状态
            {
                std::lock_guard<std::mutex> lock(g_status_mutex);

                // 确保数组大小与服务器数量一致
                if (g_source_reach.size() != g_ntp_servers.size()) {
                    g_source_reach.resize(g_ntp_servers.size(), 0);
                }
                if (g_source_poll.size() != g_ntp_servers.size()) {
                    g_source_poll.resize(g_ntp_servers.size(), 64); // 默认 64 秒
                }
                if (g_source_prev_offset.size() != g_ntp_servers.size()) {
                    g_source_prev_offset.resize(g_ntp_servers.size(), 0.0);
                }
                if (g_source_last_rx_timestamp.size() != g_ntp_servers.size()) {
                    g_source_last_rx_timestamp.resize(g_ntp_servers.size(), 0);
                }

                // 获取当前时间戳（系统启动以来的秒数）
                uint64_t uptime_ms = GetTickCount64();
                int64_t current_timestamp = static_cast<int64_t>(uptime_ms / 1000);

                // 更新源信息列表
                std::vector<SourceInfo> new_sources_info;
                for (size_t i = 0; i < query_results.size(); ++i) {
                    const auto& r = query_results[i];
                    SourceInfo info;
                    info.hostname = r.server;

                    if (r.success) {
                        info.stratum = r.measurement.stratum;
                        // 应用校准偏移
                        info.offset_ms = (r.measurement.offset_seconds + g_calibration_offset_ms / 1000.0) * 1000.0;
                        // 保存上次偏移值
                        info.prev_offset_ms = g_source_prev_offset[i];
                        // 更新上次偏移值
                        g_source_prev_offset[i] = info.offset_ms;

                        info.delay_ms = r.measurement.delay_seconds * 1000.0;
                        info.jitter_ms = r.measurement.dispersion_seconds * 1000.0;
                        // 计算根距离：delay/2 + dispersion
                        info.root_distance_ms = (r.measurement.delay_seconds / 2.0 + 
                                                r.measurement.dispersion_seconds) * 1000.0;
                        info.score = 0.0;

                        // 根据 jitter 动态调整 poll 间隔
                        g_source_poll[i] = CalculatePollInterval(r.measurement.dispersion_seconds);
                        info.poll_interval = g_source_poll[i];

                        // 使用查询时已更新的 reach 值
                        info.reach = g_source_reach[i];

                        // 计算 LastRx（使用查询时已更新的时间戳）
                        if (g_source_last_rx_timestamp[i] > 0) {
                            info.last_rx_seconds = current_timestamp - g_source_last_rx_timestamp[i];
                        } else {
                            info.last_rx_seconds = 0;
                        }

                        // 简单状态判断
                        if (r.measurement.is_valid) {
                            if (std::abs(r.measurement.offset_seconds - median.offset_seconds) < 0.010) {
                                info.status = "Candidate";
                            } else {
                                info.status = "FalseTicker";
                            }
                        } else {
                            info.status = "Unreachable";
                        }
                    } else {
                        info.stratum = 16;
                        info.offset_ms = 0.0;
                        info.prev_offset_ms = g_source_prev_offset[i];
                        info.delay_ms = 0.0;
                        info.jitter_ms = 0.0;
                        info.root_distance_ms = 0.0;
                        info.score = 0.0;
                        info.poll_interval = g_source_poll[i]; // 保持之前的 poll 值

                        // 使用查询时已更新的 reach 值
                        info.reach = g_source_reach[i];

                        // 使用查询时已计算的 LastRx
                        if (g_source_last_rx_timestamp[i] > 0) {
                            info.last_rx_seconds = current_timestamp - g_source_last_rx_timestamp[i];
                        } else {
                            info.last_rx_seconds = 0;
                        }

                        info.status = "Unreachable";
                    }

                    new_sources_info.push_back(info);
                }

                g_sources_info.swap(new_sources_info);

                // 标记最优源为 Selection（使用校准后的偏移判断）
                if (valid_measurement && !g_sources_info.empty()) {
                    double best_offset = std::abs(g_sources_info[0].offset_ms);
                    int best_idx = 0;
                    for (size_t i = 1; i < g_sources_info.size(); ++i) {
                        if (g_sources_info[i].status == "Candidate" && 
                            std::abs(g_sources_info[i].offset_ms) < best_offset) {
                            best_offset = std::abs(g_sources_info[i].offset_ms);
                            best_idx = static_cast<int>(i);
                        }
                    }
                    if (g_sources_info[best_idx].status == "Candidate") {
                        g_sources_info[best_idx].status = "Selection";
                        g_clock_status.primary_source = g_sources_info[best_idx].hostname;
                    }
                }

                if (g_clock_status.is_synced) {
                    LogInfo("System time synchronized, offset: " + 
                            std::to_string(g_clock_status.offset_ms) + " ms");
                }
            }

            // 执行调整（使用校准后的偏移）
            if (has_privilege) {
                double adjust_offset = median.offset_seconds + g_calibration_offset_ms / 1000.0;
                AdjustDecision decision = adjuster.DetermineStrategy(adjust_offset);

                ClockError adjust_err = ClockError::Success;
                if (decision.strategy == AdjustStrategy::Step) {
                    LogInfo("Step adjustment: " + std::to_string(adjust_offset * 1000.0) + " ms");
                    adjust_err = adjuster.AdjustStep(adjust_offset);
                } else if (decision.strategy == AdjustStrategy::Slew) {
                    LogInfo("Slew adjustment: " + std::to_string(decision.frequency_ppm) + " ppm");
                    adjust_err = adjuster.AdjustSlew(adjust_offset, decision.convergence_time_seconds);
                } else {
                    LogInfo("MicroStep adjustment: " + 
                            std::to_string(decision.micro_step_size_seconds * 1000000.0) + " μs");
                    adjust_err = adjuster.AdjustMicroStep(adjust_offset);
                }

                if (adjust_err != ClockError::Success) {
                    LogError("Adjustment failed: " + adjuster.ErrorToString(adjust_err) + 
                             ", last error: " + adjuster.GetLastErrorString());
                } else {
                    LogInfo("Adjustment succeeded, will verify in next sync cycle");
                    g_sync_count++;
                }
            }

        } catch (const std::exception& e) {
            LogError("Synchronization error: " + std::string(e.what()));
        }

        // 等待下一次同步
        for (int i = 0; i < g_sync_interval && g_service_running; ++i) {
            if (g_sync_pending) {
                g_sync_pending = false;
                break;
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }

    client.Cleanup();
    LogInfo("Synchronization loop stopped");
}

// ============================================================================
// 命名管道服务线程
// ============================================================================

void PipeServiceThread() {
    LogInfo("IPC pipe service started");

    while (g_service_running) {
        HANDLE pipe = CreateNamedPipeA(
            kPipeName,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            kBufferSize,
            kBufferSize,
            kPipeTimeoutMs,
            nullptr
        );

        if (pipe == INVALID_HANDLE_VALUE) {
            LogError("Failed to create named pipe");
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }

        if (!ConnectNamedPipe(pipe, nullptr)) {
            if (GetLastError() != ERROR_PIPE_CONNECTED) {
                CloseHandle(pipe);
                continue;
            }
        }

        char buffer[kBufferSize] = {0};
        DWORD bytes_read = 0;

        if (ReadFile(pipe, buffer, kBufferSize - 1, &bytes_read, nullptr)) {
            buffer[bytes_read] = '\0';

            try {
                IpcRequest req = IpcRequest::FromJson(buffer);
                IpcResponse resp;

                switch (req.command) {
                    case IpcCommand::Status: {
                        std::lock_guard<std::mutex> lock(g_status_mutex);
                        g_clock_status.uptime_seconds = (GetTickCount64() - g_uptime_start) / 1000;
                        g_clock_status.sync_count = g_sync_count;
                        resp.success = true;
                        resp.data = g_clock_status.ToJson();
                        break;
                    }
                    case IpcCommand::Sources: {
                        std::ostringstream oss;
                        oss << "[";
                        for (size_t i = 0; i < g_sources_info.size(); ++i) {
                            if (i > 0) oss << ",";
                            oss << g_sources_info[i].ToJson();
                        }
                        oss << "]";
                        resp.success = true;
                        resp.data = oss.str();
                        break;
                    }
                    case IpcCommand::Adjust: {
                        g_sync_pending = true;
                        resp.success = true;
                        resp.data = "{\"message\":\"Sync requested\"}";
                        break;
                    }
                    case IpcCommand::Version: {
                        resp.success = true;
                        resp.data = "{\"version\":\"1.0.0\",\"build_date\":\"2026-06-27\"}";
                        break;
                    }
                    case IpcCommand::Stop: {
                        g_service_running = false;
                        resp.success = true;
                        resp.data = "{\"message\":\"Service stopping\"}";
                        break;
                    }
                    default: {
                        resp.success = false;
                        resp.error_message = "Unknown command";
                        break;
                    }
                }

                std::string resp_json = resp.ToJson();
                DWORD bytes_written = 0;
                WriteFile(pipe, resp_json.c_str(), 
                         static_cast<DWORD>(resp_json.size()), &bytes_written, nullptr);

            } catch (const std::exception& e) {
                LogError("IPC request error: " + std::string(e.what()));
            }
        }

        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }

    LogInfo("IPC pipe service stopped");
}

// ============================================================================
// 服务控制处理程序
// ============================================================================

void WINAPI ServiceMain(DWORD argc, LPWSTR* argv);
void WINAPI ServiceCtrlHandler(DWORD ctrlCode);

SERVICE_STATUS_HANDLE g_service_status_handle = nullptr;
SERVICE_STATUS g_service_status = {0};

void WINAPI ServiceCtrlHandler(DWORD ctrlCode) {
    switch (ctrlCode) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN: {
            g_service_status.dwCurrentState = SERVICE_STOP_PENDING;
            SetServiceStatus(g_service_status_handle, &g_service_status);

            g_service_running = false;

            if (g_sync_thread.joinable()) {
                g_sync_thread.join();
            }

            g_service_status.dwCurrentState = SERVICE_STOPPED;
            g_service_status.dwWin32ExitCode = 0;
            g_service_status.dwCheckPoint = 0;
            g_service_status.dwWaitHint = 0;
            SetServiceStatus(g_service_status_handle, &g_service_status);

            LogInfo("Service stopped");
            break;
        }
        case SERVICE_CONTROL_INTERROGATE: {
            SetServiceStatus(g_service_status_handle, &g_service_status);
            break;
        }
        default:
            break;
    }
}

void WINAPI ServiceMain(DWORD argc, LPWSTR* argv) {
    UNREFERENCED_PARAMETER(argc);
    UNREFERENCED_PARAMETER(argv);

    g_service_status_handle = RegisterServiceCtrlHandlerW(kServiceName, ServiceCtrlHandler);
    if (!g_service_status_handle) {
        return;
    }

    g_service_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_service_status.dwCurrentState = SERVICE_START_PENDING;
    g_service_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_service_status.dwWin32ExitCode = 0;
    g_service_status.dwServiceSpecificExitCode = 0;
    g_service_status.dwCheckPoint = 0;
    g_service_status.dwWaitHint = 3000;
    SetServiceStatus(g_service_status_handle, &g_service_status);

    LogInfo("Service starting...");

    // 确保配置文件存在（不存在则创建默认配置）
    LogInfo("Checking configuration...");
    if (!mdntp::ConfigManager::EnsureDefaultConfig()) {
        LogError("Failed to ensure default config, using built-in defaults");
    }

    // 加载配置文件
    mdntp::Config config;
    std::string config_path = mdntp::ConfigManager::GetDefaultConfigPath();
    if (!mdntp::ConfigManager::LoadFromFile(config_path, config)) {
        LogWarning("Failed to load config from " + config_path + ", using defaults");
    }

    // 应用配置
    g_ntp_servers = config.servers;
    g_sync_interval = config.sync_interval;
    g_step_threshold = config.step_threshold;
    g_sync_threshold = config.sync_threshold;
    g_calibration_offset_ms = config.calibration_offset_ms;

    LogInfo("Loaded config: " + std::to_string(g_ntp_servers.size()) + " servers, interval=" + 
            std::to_string(g_sync_interval) + "s, step_threshold=" + 
            std::to_string(g_step_threshold) + "s, calibration_offset=" +
            std::to_string(g_calibration_offset_ms) + "ms");

    // 初始化 Winsock
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);

    // 记录启动时间
    g_uptime_start = GetTickCount64();

    // 启动同步线程
    g_service_running = true;
    g_sync_thread = std::thread(SynchronizationLoop);

    // 启动 IPC 管道线程
    std::thread pipe_thread(PipeServiceThread);
    pipe_thread.detach();

    g_service_status.dwCurrentState = SERVICE_RUNNING;
    g_service_status.dwCheckPoint = 0;
    g_service_status.dwWaitHint = 0;
    SetServiceStatus(g_service_status_handle, &g_service_status);

    LogInfo("Service started successfully");
}

// ============================================================================
// 服务安装/卸载
// ============================================================================

bool InstallService() {
    SC_HANDLE schSCManager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!schSCManager) {
        std::cerr << "Failed to open SC Manager\n";
        return false;
    }

    WCHAR path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);

    SC_HANDLE schService = CreateServiceW(
        schSCManager,
        kServiceName,
        kServiceDisplayName,
        SERVICE_ALL_ACCESS,
        SERVICE_WIN32_OWN_PROCESS,
        SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL,
        path,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr
    );

    if (!schService) {
        std::cerr << "Failed to create service. Error: " << GetLastError() << "\n";
        CloseServiceHandle(schSCManager);
        return false;
    }

    SERVICE_DESCRIPTIONW sd;
    sd.lpDescription = const_cast<LPWSTR>(kServiceDescription);
    ChangeServiceConfig2W(schService, SERVICE_CONFIG_DESCRIPTION, &sd);

    std::cout << "Service installed successfully.\n";
    std::cout << "Use: sc start " << kServiceName << " to start the service.\n";

    CloseServiceHandle(schService);
    CloseServiceHandle(schSCManager);
    return true;
}

bool UninstallService() {
    SC_HANDLE schSCManager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!schSCManager) {
        std::cerr << "Failed to open SC Manager\n";
        return false;
    }

    SC_HANDLE schService = OpenServiceW(schSCManager, kServiceName, SERVICE_ALL_ACCESS);
    if (!schService) {
        std::cerr << "Service not found\n";
        CloseServiceHandle(schSCManager);
        return false;
    }

    // 先停止服务
    SERVICE_STATUS ss;
    ControlService(schService, SERVICE_CONTROL_STOP, &ss);
    std::this_thread::sleep_for(std::chrono::seconds(2));

    if (!DeleteService(schService)) {
        std::cerr << "Failed to delete service. Error: " << GetLastError() << "\n";
        CloseServiceHandle(schService);
        CloseServiceHandle(schSCManager);
        return false;
    }

    std::cout << "Service uninstalled successfully.\n";

    CloseServiceHandle(schService);
    CloseServiceHandle(schSCManager);
    return true;
}

bool StartService() {
    SC_HANDLE schSCManager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!schSCManager) {
        std::cerr << "Failed to open SC Manager\n";
        return false;
    }

    SC_HANDLE schService = OpenServiceW(schSCManager, kServiceName, SERVICE_START);
    if (!schService) {
        std::cerr << "Service not found\n";
        CloseServiceHandle(schSCManager);
        return false;
    }

    if (!::StartServiceW(schService, 0, nullptr)) {
        std::cerr << "Failed to start service. Error: " << GetLastError() << "\n";
        CloseServiceHandle(schService);
        CloseServiceHandle(schSCManager);
        return false;
    }

    std::cout << "Service started successfully.\n";

    CloseServiceHandle(schService);
    CloseServiceHandle(schSCManager);
    return true;
}

// ============================================================================
// 主函数
// ============================================================================

void PrintUsage(const wchar_t* program_name) {
    std::wcout << L"MDNTP Service - High-precision NTP Time Synchronization\n\n";
    std::wcout << L"用法:\n";
    std::wcout << L"  " << program_name << L" [选项]\n\n";
    std::wcout << L"选项:\n";
    std::wcout << L"  --install     安装为 Windows 服务\n";
    std::wcout << L"  --uninstall   卸载 Windows 服务\n";
    std::wcout << L"  --start       启动服务\n";
    std::wcout << L"  --stop        停止服务\n";
    std::wcout << L"  --status      显示服务状态\n";
    std::wcout << L"  --sources     显示所有源状态\n";
    std::wcout << L"  --adjust      强制同步一次\n";
    std::wcout << L"  --version     显示版本信息\n";
    std::wcout << L"  --help        显示帮助信息\n";
    std::wcout << L"  (无参数)      作为 Windows 服务运行\n\n";
}

int wmain(int argc, wchar_t* argv[]) {
    SetConsoleOutputCP(CP_UTF8);

    if (argc > 1) {
        std::wstring arg = argv[1];

        if (arg == L"--install") {
            return InstallService() ? 0 : 1;
        } else if (arg == L"--uninstall") {
            return UninstallService() ? 0 : 1;
        } else if (arg == L"--start") {
            return StartService() ? 0 : 1;
        } else if (arg == L"--stop") {
            IpcClient client;
            if (client.Connect()) {
                IpcRequest req;
                req.command = IpcCommand::Stop;
                IpcResponse resp = client.SendRequest(req);
                client.Disconnect();
                if (resp.success) {
                    std::cout << "Service stopping...\n";
                    return 0;
                }
            }
            std::cerr << "Failed to connect to service\n";
            return 1;
        } else if (arg == L"--status") {
            IpcClient client;
            if (client.Connect()) {
                IpcRequest req;
                req.command = IpcCommand::Status;
                IpcResponse resp = client.SendRequest(req);
                client.Disconnect();

                if (resp.success) {
                    std::cout << resp.data << "\n";
                } else {
                    std::cerr << "Error: " << resp.error_message << "\n";
                }
            } else {
                std::cerr << "Failed to connect to service. Is MDNTP running?\n";
            }
            return 0;
        } else if (arg == L"--sources") {
            IpcClient client;
            if (client.Connect()) {
                IpcRequest req;
                req.command = IpcCommand::Sources;
                IpcResponse resp = client.SendRequest(req);
                client.Disconnect();

                if (resp.success) {
                    std::vector<SourceInfo> sources = ParseSourcesJson(resp.data);
                    if (!sources.empty()) {
                        PrintSourcesTable(sources);
                    } else {
                        std::cout << "No sources available. Service may still be initializing.\n";
                    }
                } else {
                    std::cerr << "Error: " << resp.error_message << "\n";
                }
            } else {
                std::cerr << "Failed to connect to service. Is MDNTP running?\n";
            }
            return 0;
        } else if (arg == L"--adjust") {
            IpcClient client;
            if (client.Connect()) {
                IpcRequest req;
                req.command = IpcCommand::Adjust;
                IpcResponse resp = client.SendRequest(req);
                client.Disconnect();

                if (resp.success) {
                    std::cout << "Sync requested\n";
                } else {
                    std::cerr << "Error: " << resp.error_message << "\n";
                }
            } else {
                std::cerr << "Failed to connect to service. Is MDNTP running?\n";
            }
            return 0;
        } else if (arg == L"--version") {
            IpcClient client;
            if (client.Connect()) {
                IpcRequest req;
                req.command = IpcCommand::Version;
                IpcResponse resp = client.SendRequest(req);
                client.Disconnect();

                if (resp.success) {
                    std::cout << resp.data << "\n";
                } else {
                    std::cerr << "Error: " << resp.error_message << "\n";
                }
            } else {
                std::cerr << "Failed to connect to service. Is MDNTP running?\n";
            }
            return 0;
        } else if (arg == L"--help" || arg == L"-h") {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::wcerr << L"未知参数: " << arg << L"\n";
            PrintUsage(argv[0]);
            return 1;
        }
    }

    // 作为 Windows 服务运行
    SERVICE_TABLE_ENTRYW serviceTable[] = {
        { const_cast<LPWSTR>(kServiceName), ServiceMain },
        { nullptr, nullptr }
    };

    if (!StartServiceCtrlDispatcherW(serviceTable)) {
        std::cerr << "StartServiceCtrlDispatcher failed. Error: " << GetLastError() << "\n";
        return 1;
    }

    return 0;
}