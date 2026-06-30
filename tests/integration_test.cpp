/**
 * @file integration_test.cpp
 * @brief MDNTP 集成测试工具
 *
 * 模拟完整的同步流程：
 *   1. NTP 查询
 *   2. 源管理
 *   3. 加权平均
 *   4. 时钟调整
 *
 * 使用多个 NTP 服务器进行测试，输出完整的同步日志。
 */

#include <iostream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>
#include <thread>
#include <chrono>
#include <algorithm>

// Windows headers
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

// MDNTP headers
#include "../include/ntp_client.h"
#include "../include/clock_adjuster.h"
#include "../include/source_manager.h"

using namespace mdntp;

// ============================================================================
// 测试配置
// ============================================================================

/// NTP 服务器列表（用于测试）
const std::vector<SourceConfig> kTestServers = {
    SourceConfig("ntp1.neu.edu.cn", 123, 0.0, 4, 10, false),
    SourceConfig("ntp.aliyun.com", 123, 0.0, 4, 10, false),
    SourceConfig("ntp.tencent.com", 123, 0.0, 4, 10, false),
    SourceConfig("pool.ntp.org", 123, 0.0, 4, 10, false)
};

/// NTP 请求超时（毫秒）
const uint32_t kNtpTimeoutMs = 3000;

/// NTP 最大重试次数
const uint32_t kNtpMaxRetries = 2;

/// 同步周期（秒）
const int kSyncInterval = 16;

/// 最大同步轮数
const int kMaxSyncRounds = 10;

/// 是否启用时钟调整
bool g_enable_adjustment = false;

// ============================================================================
// 辅助工具
// ============================================================================

/**
 * @brief FILETIME 转换为可读时间字符串
 */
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

    return std::string(buffer);
}

/**
 * @brief 格式化时间偏移
 */
std::string FormatOffset(double offset_seconds) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);

    double abs_offset = std::abs(offset_seconds);
    if (abs_offset < 0.001) {
        oss << (offset_seconds * 1000000.0) << " μs";
    } else if (abs_offset < 1.0) {
        oss << (offset_seconds * 1000.0) << " ms";
    } else {
        oss << offset_seconds << " s";
    }

    if (offset_seconds > 0) {
        oss << " (慢)";
    } else if (offset_seconds < 0) {
        oss << " (快)";
    }

    return oss.str();
}

/**
 * @brief 格式化延迟
 */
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

/**
 * @brief 检查管理员权限
 */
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

// ============================================================================
// 同步引擎
// ============================================================================

/**
 * @brief 同步引擎类
 *
 * 封装完整的同步流程：
 *   1. 初始化 NTP 客户端和时钟调整器
 *   2. 配置源管理器
 *   3. 执行同步循环
 */
class SyncEngine {
public:
    SyncEngine() : initialized_(false) {}

    ~SyncEngine() {
        Cleanup();
    }

    /**
     * @brief 初始化同步引擎
     */
    bool Initialize(bool enable_adjustment) {
        // 初始化 NTP 客户端
        auto err = ntp_client_.Initialize();
        if (err != NTPClient::Error::Success) {
            std::cerr << "[错误] NTP 客户端初始化失败: "
                      << NTPClient::ErrorToString(err) << "\n";
            return false;
        }
        std::cout << "[初始化] NTP 客户端就绪\n";

        // 初始化时钟调整器
        if (enable_adjustment) {
            if (!CheckAdminPrivilege()) {
                std::cout << "[警告] 需要管理员权限才能调整时钟\n";
                enable_adjustment = false;
            } else {
                ClockError adj_err = clock_adjuster_.EnablePrivilege();
                if (adj_err != ClockError::Success) {
                    std::cout << "[警告] 时钟调整特权启用失败: "
                              << ClockAdjuster::ErrorToString(adj_err) << "\n";
                    enable_adjustment = false;
                } else {
                    std::cout << "[初始化] 时钟调整器就绪\n";
                    std::cout << "          精确API: "
                              << (clock_adjuster_.IsPreciseApiAvailable() ? "可用" : "不可用") << "\n";
                }
            }
        }
        enable_adjustment_ = enable_adjustment;

        // 配置源管理器
        for (const auto& server : kTestServers) {
            source_manager_.AddSource(server);
            std::cout << "[初始化] 添加 NTP 源: " << server.hostname << "\n";
        }
        source_manager_.SetMinSources(1);

        initialized_ = true;
        return true;
    }

    /**
     * @brief 清理资源
     */
    void Cleanup() {
        if (initialized_) {
            ntp_client_.Cleanup();
            initialized_ = false;
        }
    }

    /**
     * @brief 执行单次同步
     */
    bool SyncOnce() {
        if (!initialized_) {
            return false;
        }

        std::cout << "\n========================================\n";
        std::cout << "[同步] 开始新一轮同步\n";
        std::cout << "========================================\n";

        // 1. 轮询所有源
        uint64_t current_time = TimeUtil::GetSystemTimeAsFileTime();
        auto sources_to_poll = source_manager_.GetSourcesToPoll(current_time);

        std::cout << "[轮询] 需要轮询 " << sources_to_poll.size() << " 个源\n";

        // 2. 对每个源进行 NTP 查询
        for (const auto& hostname : sources_to_poll) {
            NTPMeasurement measurement;
            auto err = ntp_client_.Query(hostname, kNtpDefaultPort,
                                          kNtpTimeoutMs, kNtpMaxRetries, measurement);

            if (err == NTPClient::Error::Success && measurement.is_valid) {
                // 添加测量结果到源管理器
                source_manager_.AddMeasurement(hostname, measurement);
                std::cout << "[测量] " << hostname
                          << " - offset=" << FormatOffset(measurement.offset_seconds)
                          << ", delay=" << FormatDelay(measurement.delay_seconds)
                          << ", stratum=" << (int)measurement.stratum << "\n";
            } else {
                std::cout << "[失败] " << hostname
                          << " - " << NTPClient::ErrorToString(err) << "\n";
                // 添加一个空的测量结果，标记失败
                NTPMeasurement failed_measurement;
                failed_measurement.is_valid = false;
                failed_measurement.server_addr = hostname;
                source_manager_.AddMeasurement(hostname, failed_measurement);
            }
        }

        // 3. 对所有源执行滤波和评分
        std::cout << "\n[滤波] 对所有源执行时钟滤波...\n";
        source_manager_.FilterAllSources();

        // 4. 更新评分
        std::cout << "[评分] 更新所有源的评分...\n";
        source_manager_.UpdateAllScores();

        // 5. 源选择
        std::cout << "[选择] 执行源选择算法...\n";
        source_manager_.SelectSources();

        // 6. 打印源状态
        PrintSourceStatus();

        // 7. 计算最终偏差
        double final_offset = source_manager_.CalculateFinalOffset();
        double weighted_error = source_manager_.GetWeightedError();

        std::cout << "\n[结果] 最终偏差: " << FormatOffset(final_offset) << "\n";
        std::cout << "       加权误差: " << FormatOffset(weighted_error) << "\n";

        // 8. 执行时钟调整
        if (enable_adjustment_ && std::abs(final_offset) > 0.000001) {
            AdjustDecision decision = clock_adjuster_.DetermineStrategy(std::abs(final_offset));
            std::cout << "\n[调整] 策略: " << (decision.strategy == AdjustStrategy::Step ? "Step" : "Slew") << "\n";

            ClockError adj_err = ClockError::Success;
            if (decision.strategy == AdjustStrategy::Step) {
                adj_err = clock_adjuster_.AdjustStep(final_offset);
                std::cout << "       立即跳跃调整: " << FormatOffset(final_offset) << "\n";
            } else {
                adj_err = clock_adjuster_.AdjustSlew(final_offset, decision.convergence_time_seconds);
                std::cout << "       平滑调整: " << std::fixed << std::setprecision(3)
                          << decision.frequency_ppm << " ppm\n";
                std::cout << "       收敛时间: " << decision.convergence_time_seconds << " 秒\n";
            }

            if (adj_err != ClockError::Success) {
                std::cerr << "[错误] 时钟调整失败: " << ClockAdjuster::ErrorToString(adj_err) << "\n";
            } else {
                std::cout << "       调整成功\n";
            }
        } else if (!enable_adjustment_) {
            std::cout << "\n[调整] 时钟调整已禁用（需要管理员权限）\n";
        }

        // 9. 打印时钟状态
        PrintClockStatus();

        return true;
    }

    /**
     * @brief 运行同步循环
     */
    void Run(int rounds) {
        std::cout << "\n========================================\n";
        std::cout << "MDNTP 集成测试\n";
        std::cout << "========================================\n";
        std::cout << "同步轮数: " << rounds << "\n";
        std::cout << "同步间隔: " << kSyncInterval << " 秒\n";
        std::cout << "时钟调整: " << (enable_adjustment_ ? "启用" : "禁用") << "\n";
        std::cout << "测试服务器数量: " << kTestServers.size() << "\n";
        std::cout << "========================================\n";

        for (int i = 0; i < rounds; ++i) {
            std::cout << "\n\n";
            std::cout << "****************************************\n";
            std::cout << "* 第 " << (i + 1) << "/" << rounds << " 轮同步\n";
            std::cout << "****************************************\n";

            SyncOnce();

            if (i < rounds - 1) {
                std::cout << "\n[等待] " << kSyncInterval << " 秒后进行下一轮同步...\n";
                std::this_thread::sleep_for(std::chrono::seconds(kSyncInterval));
            }
        }

        // 打印最终统计
        PrintFinalStatistics();
    }

private:
    /**
     * @brief 打印源状态
     */
    void PrintSourceStatus() {
        std::cout << "\n[源状态]\n";
        std::cout << std::left << std::setw(25) << "服务器"
                  << std::setw(12) << "状态"
                  << std::setw(12) << "Stratum"
                  << std::setw(15) << "Offset"
                  << std::setw(15) << "Delay"
                  << std::setw(15) << "Jitter"
                  << std::setw(10) << "Score"
                  << "\n";
        std::cout << std::string(100, '-') << "\n";

        const auto& sources = source_manager_.GetAllSources();
        for (const auto& source : sources) {
            std::cout << std::left << std::setw(25) << source.config.hostname
                      << std::setw(12) << SourceStateToString(source.state)
                      << std::setw(12) << (int)source.stratum
                      << std::setw(15) << FormatOffset(source.current_offset)
                      << std::setw(15) << FormatDelay(source.current_delay)
                      << std::setw(15) << FormatDelay(source.current_jitter)
                      << std::fixed << std::setprecision(3) << std::setw(10) << source.score
                      << "\n";
        }
    }

    /**
     * @brief 打印时钟状态
     */
    void PrintClockStatus() {
        auto status = source_manager_.GetOverallClockStatus();

        std::cout << "\n[时钟状态]\n";
        std::cout << "  已同步: " << (status.is_synchronized ? "是" : "否") << "\n";
        std::cout << "  最终偏差: " << FormatOffset(status.final_offset) << "\n";
        std::cout << "  加权误差: " << FormatOffset(status.weighted_error) << "\n";
        std::cout << "  选中源: " << status.selected_count << "/" << status.total_count << "\n";

        if (enable_adjustment_) {
            auto clock_status = clock_adjuster_.GetClockStatus();
            std::cout << "  频率调整: " << std::fixed << std::setprecision(3)
                      << clock_status.frequency_ppm << " ppm\n";
            std::cout << "  正在调整: " << (clock_status.is_adjusting ? "是" : "否") << "\n";
        }
    }

    /**
     * @brief 打印最终统计
     */
    void PrintFinalStatistics() {
        std::cout << "\n\n========================================\n";
        std::cout << "测试统计\n";
        std::cout << "========================================\n";

        const auto& sources = source_manager_.GetAllSources();
        int reachable_count = 0;
        int valid_count = 0;
        double best_offset = 1e9;
        std::string best_source;

        for (const auto& source : sources) {
            if (source.IsReachable()) {
                reachable_count++;
            }
            if (source.IsValid()) {
                valid_count++;
                if (std::abs(source.current_offset) < std::abs(best_offset)) {
                    best_offset = source.current_offset;
                    best_source = source.config.hostname;
                }
            }
        }

        std::cout << "可达源数量: " << reachable_count << "/" << sources.size() << "\n";
        std::cout << "有效源数量: " << valid_count << "/" << sources.size() << "\n";
        std::cout << "最佳源: " << best_source << "\n";
        std::cout << "最佳偏差: " << FormatOffset(best_offset) << "\n";
        std::cout << "\n========================================\n";
        std::cout << "集成测试完成\n";
        std::cout << "========================================\n";
    }

private:
    NTPClient ntp_client_;
    ClockAdjuster clock_adjuster_;
    SourceManager source_manager_;
    bool initialized_;
    bool enable_adjustment_;
};

// ============================================================================
// 主函数
// ============================================================================

void PrintUsage(const char* program_name) {
    std::cout << "MDNTP 集成测试工具\n\n";
    std::cout << "用法:\n";
    std::cout << "  " << program_name << " [选项]\n\n";
    std::cout << "选项:\n";
    std::cout << "  --adjust     启用时钟调整（需要管理员权限）\n";
    std::cout << "  --rounds=N   设置同步轮数（默认 " << kMaxSyncRounds << "）\n";
    std::cout << "  --help       显示帮助信息\n\n";
    std::cout << "示例:\n";
    std::cout << "  " << program_name << " --adjust --rounds=5\n";
    std::cout << "  " << program_name << " --rounds=10\n";
}

int main(int argc, char* argv[]) {
    // 设置控制台输出编码
    SetConsoleOutputCP(CP_UTF8);

    bool enable_adjustment = false;
    int rounds = kMaxSyncRounds;

    // 解析命令行参数
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--adjust") {
            enable_adjustment = true;
        } else if (arg.find("--rounds=") == 0) {
            rounds = std::stoi(arg.substr(9));
            if (rounds <= 0) {
                rounds = kMaxSyncRounds;
            }
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::cerr << "未知参数: " << arg << "\n";
            PrintUsage(argv[0]);
            return 1;
        }
    }

    // 创建同步引擎
    SyncEngine engine;

    // 初始化
    if (!engine.Initialize(enable_adjustment)) {
        std::cerr << "[错误] 初始化失败\n";
        return 1;
    }

    // 运行测试
    engine.Run(rounds);

    return 0;
}