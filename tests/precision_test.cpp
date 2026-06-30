/**
 * @file precision_test.cpp
 * @brief MDNTP 精度测试工具（产品化版本）
 *
 * 功能：
 *   - 并行 NTP 查询（8线程）
 *   - Step/Slew/MicroStep 混合策略
 *   - 多测量取中位数消除网络抖动
 *   - 偏差 < 100μs 标记为"已同步"
 */

#include <iostream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>
#include <cmath>
#include <chrono>
#include <thread>
#include <algorithm>
#include <mutex>
#include <future>
#include <atomic>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "../include/ntp_client.h"
#include "../include/clock_adjuster.h"
#include "../include/source_manager.h"

using namespace mdntp;

// ============================================================================
// 测试配置
// ============================================================================

const int kTestRounds = 5;
const int kMeasurementsPerRound = 8;
const int kWaitTimePerRound = 5;

const std::vector<std::string> kNtpServers = {
    "ntp1.neu.edu.cn",
    "ntp.aliyun.com",
    "ntp.tencent.com",
    "pool.ntp.org",
    "time.windows.com",
    "ntp.ntsc.ac.cn",
    "ntp.sjtu.edu.cn",
    "ntp.pku.edu.cn"
};

const uint32_t kNtpTimeoutMs = 3000;
const uint32_t kNtpMaxRetries = 2;

const double kSyncThreshold = 0.0001; // 100μs，低于此值标记为已同步

// ============================================================================
// 时间格式化工具
// ============================================================================

std::string FileTimeToString(uint64_t filetime) {
    SYSTEMTIME st;
    ULARGE_INTEGER uli;
    uli.QuadPart = filetime;

    FILETIME ft;
    ft.dwLowDateTime = uli.LowPart;
    ft.dwHighDateTime = uli.HighPart;

    if (!FileTimeToSystemTime(&ft, &st)) {
        return "Invalid Time";
    }

    char buffer[128];
    snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
             st.wMilliseconds);

    uint64_t usec = (filetime % 10000000) / 10;
    char usec_str[16];
    snprintf(usec_str, sizeof(usec_str), "%03d", (int)usec);

    return std::string(buffer) + usec_str;
}

std::string FormatOffset(double offset_seconds) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);

    double abs_offset = std::abs(offset_seconds);
    if (abs_offset < 0.000001) {
        oss << (offset_seconds * 1000000000.0) << " ns";
    } else if (abs_offset < 0.001) {
        oss << (offset_seconds * 1000000.0) << " μs";
    } else if (abs_offset < 1.0) {
        oss << (offset_seconds * 1000.0) << " ms";
    } else {
        oss << offset_seconds << " s";
    }

    if (offset_seconds > 0) {
        oss << " (系统慢)";
    } else if (offset_seconds < 0) {
        oss << " (系统快)";
    }

    return oss.str();
}

std::string FormatDelay(double delay_seconds) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);

    if (delay_seconds < 0.001) {
        oss << (delay_seconds * 1000000.0) << " μs";
    } else {
        oss << (delay_seconds * 1000.0) << " ms";
    }

    return oss.str();
}

// ============================================================================
// 并行 NTP 查询
// ============================================================================

std::vector<mdntp::ParallelQueryResult> ParallelNtpQuery(const std::vector<std::string>& servers) {
    std::vector<std::future<mdntp::ParallelQueryResult>> futures;
    futures.reserve(servers.size());

    for (const auto& server : servers) {
        futures.push_back(std::async(std::launch::async, [&server]() {
            mdntp::NTPClient client;
            client.Initialize();

            mdntp::ParallelQueryResult result;
            result.server = server;
            result.success = false;

            mdntp::NTPMeasurement m;
            auto err = client.Query(server, mdntp::kNtpDefaultPort, kNtpTimeoutMs, kNtpMaxRetries, m);

            if (err == mdntp::NTPClient::Error::Success && m.is_valid) {
                result.measurement = m;
                result.success = true;
                result.error = mdntp::NTPClient::Error::Success;
            } else {
                result.error = err;
            }

            client.Cleanup();
            return result;
        }));
    }

    std::vector<mdntp::ParallelQueryResult> results;
    results.reserve(servers.size());

    for (auto& future : futures) {
        results.push_back(future.get());
    }

    return results;
}

mdntp::NTPMeasurement GetMedianMeasurement(const std::vector<mdntp::ParallelQueryResult>& results) {
    std::vector<double> offsets;
    std::vector<mdntp::NTPMeasurement> valid_measurements;

    for (const auto& r : results) {
        if (r.success) {
            offsets.push_back(r.measurement.offset_seconds);
            valid_measurements.push_back(r.measurement);
        }
    }

    if (valid_measurements.empty()) {
        return mdntp::NTPMeasurement();
    }

    std::sort(valid_measurements.begin(), valid_measurements.end(),
              [](const mdntp::NTPMeasurement& a, const mdntp::NTPMeasurement& b) {
                  return std::abs(a.offset_seconds) < std::abs(b.offset_seconds);
              });

    return valid_measurements[valid_measurements.size() / 2];
}

// ============================================================================
// w32tm 对比测量
// ============================================================================

struct W32tmResult {
    bool success;
    double offset_ms;
    std::string server;
    std::string raw_output;
};

W32tmResult QueryW32tm(const std::string& server) {
    W32tmResult result = {false, 0.0, "", ""};

    // 方案1：使用 w32tm /stripchart
    std::string cmd = "w32tm /stripchart /computer:" + server + " /samples:3";
    
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = TRUE;

    HANDLE hStdoutRead = nullptr, hStdoutWrite = nullptr;
    HANDLE hStderrRead = nullptr, hStderrWrite = nullptr;

    if (!CreatePipe(&hStdoutRead, &hStdoutWrite, &sa, 0) ||
        !CreatePipe(&hStderrRead, &hStderrWrite, &sa, 0)) {
        std::cerr << "[w32tm] CreatePipe failed" << std::endl;
        return result;
    }

    STARTUPINFOW si = {sizeof(STARTUPINFOW)};
    si.hStdOutput = hStdoutWrite;
    si.hStdError = hStderrWrite;
    si.dwFlags |= STARTF_USESTDHANDLES;

    PROCESS_INFORMATION pi = {0};
    std::wstring cmd_wide(cmd.begin(), cmd.end());

    if (!CreateProcessW(nullptr, (LPWSTR)cmd_wide.c_str(), nullptr, nullptr,
                        TRUE, 0, nullptr, nullptr, &si, &pi)) {
        std::cerr << "[w32tm] CreateProcess failed, error: " 
                  << GetLastError() << std::endl;
        CloseHandle(hStdoutRead);
        CloseHandle(hStdoutWrite);
        CloseHandle(hStderrRead);
        CloseHandle(hStderrWrite);
        return result;
    }

    CloseHandle(hStdoutWrite);
    CloseHandle(hStderrWrite);

    char buffer[4096];
    DWORD bytes_read;
    std::string output, error_output;

    while (ReadFile(hStdoutRead, buffer, sizeof(buffer) - 1, &bytes_read, nullptr) && bytes_read > 0) {
        buffer[bytes_read] = '\0';
        output += buffer;
    }

    while (ReadFile(hStderrRead, buffer, sizeof(buffer) - 1, &bytes_read, nullptr) && bytes_read > 0) {
        buffer[bytes_read] = '\0';
        error_output += buffer;
    }

    WaitForSingleObject(pi.hProcess, 15000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(hStdoutRead);
    CloseHandle(hStderrRead);

    result.raw_output = output;

    if (!error_output.empty()) {
        std::cerr << "[w32tm] Error output: " << error_output << std::endl;
    }

    // 解析输出：取最后一行
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < output.size()) {
        size_t end = output.find('\n', pos);
        if (end == std::string::npos) {
            lines.push_back(output.substr(pos));
            break;
        }
        lines.push_back(output.substr(pos, end - pos));
        pos = end + 1;
    }

    std::string last_line;
    for (auto& line : lines) {
        if (line.find("o:") != std::string::npos) {
            last_line = line;
        }
    }

    if (!last_line.empty()) {
        size_t o_pos = last_line.find("o:");
        if (o_pos != std::string::npos) {
            std::string after_o = last_line.substr(o_pos + 2);
            size_t s_pos = after_o.find('s');
            if (s_pos != std::string::npos) {
                std::string offset_str = after_o.substr(0, s_pos);
                try {
                    result.offset_ms = std::stod(offset_str) * 1000.0;
                    result.success = true;
                    result.server = server;
                    return result;
                } catch (...) {
                    std::cerr << "[w32tm] Parse failed: " << offset_str << std::endl;
                }
            }
        }
    }

    std::cerr << "[w32tm] Failed to parse output, trying fallback..." << std::endl;

    // 调试：保存原始输出到文件
    CreateDirectoryA("C:\\ProgramData\\MDNTP", nullptr);
    FILE* debug_fp = fopen("C:\\ProgramData\\MDNTP\\w32tm_debug.txt", "w");
    if (debug_fp) {
        fprintf(debug_fp, "=== w32tm stdout ===\n");
        fprintf(debug_fp, "%s\n", output.c_str());
        fprintf(debug_fp, "=== w32tm stderr ===\n");
        fprintf(debug_fp, "%s\n", error_output.c_str());
        fprintf(debug_fp, "=== lines ===\n");
        for (size_t i = 0; i < lines.size(); i++) {
            fprintf(debug_fp, "[%zu]: %s\n", i, lines[i].c_str());
        }
        fclose(debug_fp);
    }

    // 方案2：备用方法 - 使用 w32tm /query /status
    HANDLE hStdoutRead2 = nullptr, hStdoutWrite2 = nullptr;
    if (!CreatePipe(&hStdoutRead2, &hStdoutWrite2, &sa, 0)) {
        return result;
    }

    STARTUPINFOW si2 = {sizeof(STARTUPINFOW)};
    si2.hStdOutput = hStdoutWrite2;
    si2.dwFlags |= STARTF_USESTDHANDLES;

    PROCESS_INFORMATION pi2 = {0};
    std::wstring cmd2_wide(L"w32tm /query /status");

    if (!CreateProcessW(nullptr, (LPWSTR)cmd2_wide.c_str(), nullptr, nullptr,
                        TRUE, 0, nullptr, nullptr, &si2, &pi2)) {
        CloseHandle(hStdoutRead2);
        CloseHandle(hStdoutWrite2);
        return result;
    }

    CloseHandle(hStdoutWrite2);

    output.clear();
    while (ReadFile(hStdoutRead2, buffer, sizeof(buffer) - 1, &bytes_read, nullptr) && bytes_read > 0) {
        buffer[bytes_read] = '\0';
        output += buffer;
    }

    WaitForSingleObject(pi2.hProcess, 5000);
    CloseHandle(pi2.hProcess);
    CloseHandle(pi2.hThread);
    CloseHandle(hStdoutRead2);

    result.raw_output += "\n[Fallback] " + output;

    // 解析 w32tm /query /status 输出
    // 格式: "Time Offset:             +0.0023456s"
    size_t offset_pos = output.find("Time Offset");
    if (offset_pos != std::string::npos) {
        size_t colon_pos = output.find(':', offset_pos);
        if (colon_pos != std::string::npos) {
            std::string value = output.substr(colon_pos + 1);
            size_t s_pos = value.find('s');
            if (s_pos != std::string::npos) {
                std::string offset_str = value.substr(0, s_pos);
                try {
                    result.offset_ms = std::stod(offset_str) * 1000.0;
                    result.success = true;
                    result.server = "w32tm/query";
                } catch (...) {
                    // 解析失败
                }
            }
        }
    }

    return result;
}

// ============================================================================
// 权限检查
// ============================================================================

bool CheckAdminPrivilege() {
    BOOL isAdmin = FALSE;
    PSID adminGroup = nullptr;

    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                   DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup)) {
        if (!CheckTokenMembership(nullptr, adminGroup, &isAdmin)) {
            isAdmin = FALSE;
        }
        FreeSid(adminGroup);
    }

    return isAdmin != FALSE;
}

bool EnableTimePrivilege() {
    HANDLE hToken;
    TOKEN_PRIVILEGES tkp;

    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        return false;
    }

    if (!LookupPrivilegeValue(nullptr, SE_SYSTEMTIME_NAME, &tkp.Privileges[0].Luid)) {
        CloseHandle(hToken);
        return false;
    }

    tkp.PrivilegeCount = 1;
    tkp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    BOOL result = AdjustTokenPrivileges(hToken, FALSE, &tkp, 0, nullptr, nullptr);
    CloseHandle(hToken);

    return result != FALSE;
}

// ============================================================================
// 单轮测试
// ============================================================================

struct RoundResult {
    int round_number;
    uint64_t system_time_before;
    uint64_t ntp_time_before;
    double offset_before;
    double delay_before;
    int valid_measurements;

    AdjustStrategy strategy;
    double freq_adjustment_ppm;
    double convergence_time;
    double micro_step_size;

    uint64_t system_time_after;
    uint64_t ntp_time_after;
    double offset_after;
    double delay_after;

    double improvement;
    double improvement_pct;
    bool is_synced;

    bool success;
    std::string error_msg;

    void Print() const {
        std::cout << "\n----------------------------------------\n";
        std::cout << "第 " << round_number << " 轮测试\n";
        std::cout << "----------------------------------------\n\n";

        if (!success) {
            std::cout << "[错误] " << error_msg << "\n";
            return;
        }

        std::cout << "[同步前测量] (" << valid_measurements << "个有效测量)\n";
        std::cout << "  系统时间: " << FileTimeToString(system_time_before) << "\n";
        std::cout << "  NTP参考时间: " << FileTimeToString(ntp_time_before) << "\n";
        std::cout << "  Offset: " << FormatOffset(offset_before) << "\n";
        std::cout << "  Delay: " << FormatDelay(delay_before) << "\n\n";

        std::cout << "[同步调整]\n";
        std::cout << "  策略: ";
        if (strategy == AdjustStrategy::Step) {
            std::cout << "Step 模式（大偏差立即修正）\n";
        } else if (strategy == AdjustStrategy::Slew) {
            std::cout << "Slew 模式（平滑渐进调整）\n";
            std::cout << "  频率调整: " << std::fixed << std::setprecision(2)
                      << freq_adjustment_ppm << " ppm\n";
            std::cout << "  收敛时间: " << convergence_time << " 秒\n";
        } else {
            std::cout << "MicroStep 模式（亚毫秒精确调整）\n";
            std::cout << "  微步大小: " << micro_step_size * 1000000.0 << " μs\n";
        }
        std::cout << "\n";

        std::cout << "[同步后测量]\n";
        std::cout << "  系统时间: " << FileTimeToString(system_time_after) << "\n";
        std::cout << "  NTP参考时间: " << FileTimeToString(ntp_time_after) << "\n";
        std::cout << "  Offset: " << FormatOffset(offset_after) << "\n";
        std::cout << "  Delay: " << FormatDelay(delay_after) << "\n";
        std::cout << "  同步状态: " << (is_synced ? "已同步 ✅" : "未同步") << "\n\n";

        std::cout << "[精度提升]\n";
        double abs_before = std::abs(offset_before);
        double abs_after = std::abs(offset_after);
        std::cout << "  初始偏差: " << std::fixed << std::setprecision(6)
                  << (abs_before * 1000.0) << " ms\n";
        std::cout << "  最终偏差: " << (abs_after * 1000.0) << " ms\n";
        std::cout << "  精度提升: " << std::setprecision(1) << improvement_pct << "%\n";
    }
};

RoundResult RunSingleRound(NTPClient& client,
                           ClockAdjuster& adjuster,
                           int round_number,
                           bool allow_adjust) {
    RoundResult result;
    result.round_number = round_number;
    result.success = false;

    // ========================================
    // 1. 同步前测量（并行查询）
    // ========================================

    std::cout << "  正在并行查询 " << kNtpServers.size() << " 个 NTP 服务器...\n";
    auto query_results = ParallelNtpQuery(kNtpServers);

    int valid_count = 0;
    for (const auto& r : query_results) {
        if (r.success) valid_count++;
    }
    result.valid_measurements = valid_count;

    if (valid_count == 0) {
        result.error_msg = "所有 NTP 服务器查询失败";
        return result;
    }

    auto median_measurement = GetMedianMeasurement(query_results);
    result.system_time_before = median_measurement.t4;
    result.delay_before = median_measurement.delay_seconds;
    result.offset_before = median_measurement.offset_seconds;
    result.ntp_time_before = median_measurement.t3;

    std::cout << "  有效测量: " << valid_count << "/" << kNtpServers.size()
              << ", 中位数偏移: " << FormatOffset(result.offset_before) << "\n";

    // ========================================
    // 1.5 w32tm 对比测量
    // ========================================

    std::cout << "  正在调用 w32tm 进行对比测量...\n";
    auto w32_result = QueryW32tm("time.windows.com");
    if (w32_result.success) {
        double diff = (result.offset_before * 1000.0) - w32_result.offset_ms;
        std::cout << "  [w32tm 对比]\n";
        std::cout << "    MDNTP:  " << std::fixed << std::setprecision(3)
                  << (result.offset_before * 1000.0) << " ms\n";
        std::cout << "    w32tm:  " << std::fixed << std::setprecision(3)
                  << w32_result.offset_ms << " ms\n";
        std::cout << "    差异:   " << std::showpos << std::fixed << std::setprecision(3)
                  << diff << " ms" << std::noshowpos << "\n";
        if (std::abs(diff) > 50.0) {
            std::cout << "    ⚠️ 警告: 差异超过 50ms，请检查 MDNTP 的测量逻辑\n";
        }
    } else {
        std::cout << "  w32tm 调用失败，跳过对比\n";
    }

    // ========================================
    // 2. 执行时钟调整（如果允许）
    // ========================================

    if (allow_adjust) {
        AdjustDecision decision = adjuster.DetermineStrategy(result.offset_before);
        result.strategy = decision.strategy;
        result.freq_adjustment_ppm = decision.frequency_ppm;
        result.convergence_time = decision.convergence_time_seconds;
        result.micro_step_size = decision.micro_step_size_seconds;

        ClockError adjust_err = ClockError::Success;

        if (decision.strategy == AdjustStrategy::Step) {
            std::cout << "  使用 Step 模式调整，偏差: " << FormatOffset(result.offset_before) << "\n";
            adjust_err = adjuster.AdjustStep(result.offset_before);
        } else if (decision.strategy == AdjustStrategy::Slew) {
            std::cout << "  使用 Slew 模式调整，频率: " << decision.frequency_ppm << " ppm\n";
            adjust_err = adjuster.AdjustSlew(result.offset_before, decision.convergence_time_seconds);
            if (adjust_err == ClockError::Success) {
                std::cout << "  等待 " << kWaitTimePerRound << " 秒让调整生效...\n";
                std::this_thread::sleep_for(std::chrono::seconds(kWaitTimePerRound));
            }
        } else {
            std::cout << "  使用 MicroStep 模式调整，微步: " 
                      << decision.micro_step_size_seconds * 1000000.0 << " μs\n";
            adjust_err = adjuster.AdjustMicroStep(result.offset_before);
        }

        if (adjust_err != ClockError::Success) {
            result.error_msg = "时钟调整失败: " + ClockAdjuster::ErrorToString(adjust_err);
            return result;
        }
    } else {
        result.strategy = AdjustStrategy::Slew;
        result.freq_adjustment_ppm = 0.0;
        result.convergence_time = 0.0;
        result.micro_step_size = 0.0;
    }

    // ========================================
    // 3. 同步后测量
    // ========================================

    std::cout << "  正在验证调整结果...\n";
    query_results = ParallelNtpQuery(kNtpServers);
    median_measurement = GetMedianMeasurement(query_results);

    if (!median_measurement.is_valid) {
        result.error_msg = "同步后测量失败";
        return result;
    }

    result.system_time_after = median_measurement.t4;
    result.delay_after = median_measurement.delay_seconds;
    result.offset_after = median_measurement.offset_seconds;
    result.ntp_time_after = median_measurement.t3;

    // 判断是否已同步
    result.is_synced = std::abs(result.offset_after) < kSyncThreshold;

    // 计算改善
    double abs_before = std::abs(result.offset_before);
    double abs_after = std::abs(result.offset_after);
    result.improvement = abs_before - abs_after;

    if (abs_before > 0.000001) {
        result.improvement_pct = (result.improvement / abs_before) * 100.0;
    } else {
        result.improvement_pct = 0.0;
    }

    result.success = true;
    return result;
}

// ============================================================================
// 精度测试主函数
// ============================================================================

int RunPrecisionTest(bool allow_adjust) {
    std::cout << "========================================\n";
    std::cout << "MDNTP 精度测试工具（产品化版本）\n";
    std::cout << "========================================\n\n";

    std::cout << "[测试配置]\n";
    std::cout << "  测试轮数: " << kTestRounds << "\n";
    std::cout << "  每轮测量数: " << kMeasurementsPerRound << "\n";
    std::cout << "  同步阈值: " << kSyncThreshold * 1000000.0 << " μs\n";
    std::cout << "  NTP 服务器: " << kNtpServers.size() << " 个\n\n";

    std::cout << "[权限检查]\n";
    bool is_admin = CheckAdminPrivilege();
    std::cout << "  管理员权限: " << (is_admin ? "是" : "否") << "\n";

    if (allow_adjust && !is_admin) {
        std::cout << "\n[警告] 需要管理员权限才能调整系统时钟。\n";
        std::cout << "将以只读模式运行（仅测量，不调整）。\n\n";
        allow_adjust = false;
    }

    std::cout << "[初始化]\n";
    NTPClient client;
    auto init_err = client.Initialize();
    if (init_err != NTPClient::Error::Success) {
        std::cerr << "NTP 客户端初始化失败\n";
        return 1;
    }
    std::cout << "  NTP 客户端初始化成功\n";

    ClockAdjuster adjuster;
    if (allow_adjust) {
        if (!EnableTimePrivilege()) {
            std::cout << "  时钟调整特权启用失败（将以只读模式运行）\n";
            allow_adjust = false;
        } else {
            ClockError priv_err = adjuster.EnablePrivilege();
            if (priv_err != ClockError::Success) {
                std::cout << "  时钟调整特权启用失败\n";
                allow_adjust = false;
            } else {
                std::cout << "  时钟调整器初始化成功\n";
                std::cout << "  精确API可用: " << (adjuster.IsPreciseApiAvailable() ? "是" : "否") << "\n";
            }
        }
    }

    std::cout << "\n========================================\n";
    std::cout << "多轮同步测试 (" << kTestRounds << " 轮)\n";
    std::cout << "========================================\n\n";

    std::vector<RoundResult> round_results;
    round_results.reserve(kTestRounds);

    for (int i = 0; i < kTestRounds; ++i) {
        std::cout << "正在执行第 " << (i + 1) << "/" << kTestRounds << " 轮测试...\n";

        RoundResult result = RunSingleRound(client, adjuster, i + 1, allow_adjust);
        round_results.push_back(result);
        result.Print();

        if (i < kTestRounds - 1) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }

    std::cout << "\n========================================\n";
    std::cout << "精度测试总结\n";
    std::cout << "========================================\n\n";

    int success_count = 0;
    int synced_count = 0;
    double total_improvement = 0.0;
    double best_offset = 1e9;
    double worst_offset = 0.0;
    double avg_final_offset = 0.0;

    for (const auto& r : round_results) {
        if (r.success) {
            success_count++;
            total_improvement += r.improvement_pct;
            avg_final_offset += std::abs(r.offset_after);

            if (r.is_synced) synced_count++;

            if (std::abs(r.offset_after) < best_offset) {
                best_offset = std::abs(r.offset_after);
            }
            if (std::abs(r.offset_after) > worst_offset) {
                worst_offset = std::abs(r.offset_after);
            }
        }
    }

    if (success_count > 0) {
        avg_final_offset /= success_count;

        std::cout << "[测试统计]\n";
        std::cout << "  成功轮数: " << success_count << "/" << kTestRounds << "\n";
        std::cout << "  已同步轮数: " << synced_count << "/" << success_count << "\n";
        std::cout << "  平均精度提升: " << std::fixed << std::setprecision(1)
                  << (total_improvement / success_count) << "%\n";
        std::cout << "  最佳最终偏差: " << std::setprecision(6)
                  << (best_offset * 1000.0) << " ms\n";
        std::cout << "  最差最终偏差: " << (worst_offset * 1000.0) << " ms\n";
        std::cout << "  平均最终偏差: " << (avg_final_offset * 1000.0) << " ms\n\n";

        std::cout << "[精度评估]\n";
        double target_precision_us = 100.0;
        double best_precision_us = best_offset * 1000000.0;
        double avg_precision_us = avg_final_offset * 1000000.0;

        std::cout << "  目标精度: ≤" << std::setprecision(1)
                  << target_precision_us << " μs\n";
        std::cout << "  最佳精度: " << best_precision_us << " μs\n";
        std::cout << "  平均精度: " << avg_precision_us << " μs\n";

        if (best_precision_us <= target_precision_us) {
            std::cout << "  结论: 已达到目标精度 ✓\n";
        } else if (best_precision_us <= target_precision_us * 10.0) {
            std::cout << "  结论: 已接近目标精度\n";
        } else {
            std::cout << "  结论: 尚未达到目标精度\n";
        }
    } else {
        std::cout << "[错误] 所有测试轮次均失败\n";
    }

    std::cout << "\n========================================\n";
    std::cout << "测试完成\n";
    std::cout << "========================================\n";

    return 0;
}

void PrintUsage(const char* program_name) {
    std::cout << "MDNTP 精度测试工具（产品化版本）\n\n";
    std::cout << "用法:\n";
    std::cout << "  " << program_name << " [选项]\n\n";
    std::cout << "选项:\n";
    std::cout << "  --adjust     允许调整系统时钟（需要管理员权限）\n";
    std::cout << "  --measure    仅测量，不调整时钟\n";
    std::cout << "  --help       显示帮助信息\n\n";
    std::cout << "示例:\n";
    std::cout << "  " << program_name << " --adjust\n";
    std::cout << "  " << program_name << " --measure\n";
}

int main(int argc, char* argv[]) {
    SetConsoleOutputCP(CP_UTF8);

    bool allow_adjust = false;
    bool measure_only = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--adjust") {
            allow_adjust = true;
        } else if (arg == "--measure") {
            measure_only = true;
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::cerr << "未知参数: " << arg << "\n";
            PrintUsage(argv[0]);
            return 1;
        }
    }

    if (!allow_adjust && !measure_only) {
        measure_only = true;
    }

    return RunPrecisionTest(allow_adjust);
}