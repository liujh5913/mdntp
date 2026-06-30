/**
 * @file clock_adjuster.cpp
 * @brief Windows 系统时钟调整模块 - 实现文件
 */

#define NOMINMAX

#include "clock_adjuster.h"
#include "ntp_client.h"  // 用于 TimeUtil::Reinitialize()
#include <sstream>
#include <iomanip>
#include <cmath>
#include <limits>
#include <vector>
#include <iostream>  // 【新增】用于日志输出

namespace mdntp {

// ============================================================================
// 数据结构实现
// ============================================================================

ClockStatus::ClockStatus()
    : current_offset_seconds(0.0)
    , frequency_ppm(0.0)
    , is_adjusting(false)
    , adjustment_progress(0.0)
    , remaining_offset_seconds(0.0)
    , last_adjustment_time(0)
    , adjustment_start_time(0)
{
}

std::string ClockStatus::ToString() const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6);
    oss << "ClockStatus {"
        << " offset=" << current_offset_seconds << "s"
        << ", freq=" << frequency_ppm << "ppm"
        << ", adjusting=" << (is_adjusting ? "true" : "false")
        << ", progress=" << (adjustment_progress * 100.0) << "%"
        << ", remaining=" << remaining_offset_seconds << "s"
        << " }";
    return oss.str();
}

AdjustDecision::AdjustDecision()
    : strategy(AdjustStrategy::Step)
    , target_offset_seconds(0.0)
    , convergence_time_seconds(0.0)
    , frequency_ppm(0.0)
    , step_offset_seconds(0.0)
    , micro_step_size_seconds(0.0)
{
}

std::string AdjustDecision::ToString() const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6);
    oss << "AdjustDecision {";
    if (strategy == AdjustStrategy::Step) {
        oss << " strategy=Step";
    } else if (strategy == AdjustStrategy::Slew) {
        oss << " strategy=Slew";
    } else {
        oss << " strategy=MicroStep";
    }
    oss << ", target_offset=" << target_offset_seconds << "s"
        << ", convergence=" << convergence_time_seconds << "s"
        << ", freq=" << frequency_ppm << "ppm"
        << ", step_offset=" << step_offset_seconds << "s";
    if (strategy == AdjustStrategy::MicroStep) {
        oss << ", micro_step=" << micro_step_size_seconds << "s";
    }
    oss << " }";
    return oss.str();
}

// ============================================================================
// ClockAdjuster 实现
// ============================================================================

ClockAdjuster::ClockAdjuster()
    : privilege_enabled_(false)
    , precise_api_available_(false)
    , clock_status_()
    , last_error_str_()
    , set_system_time_adjustment_precise_(nullptr)
{
    InitializeApi();
}

ClockAdjuster::~ClockAdjuster() {
    // 如果正在调整，停止调整
    if (clock_status_.is_adjusting) {
        StopAdjustment();
    }
}

void ClockAdjuster::InitializeApi() {
    DetectPreciseApi();
}

void ClockAdjuster::DetectPreciseApi() {
    // SetSystemTimeAdjustmentPrecise 是 Windows 10 版本 1607+ 的 API
    // 需要动态加载以支持早期 Windows 版本

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    if (hKernel32 != nullptr) {
        set_system_time_adjustment_precise_ =
            reinterpret_cast<SetSystemTimeAdjustmentPrecise_t>(
                GetProcAddress(hKernel32, "SetSystemTimeAdjustmentPrecise")
            );

        if (set_system_time_adjustment_precise_ != nullptr) {
            precise_api_available_ = true;
        } else {
            precise_api_available_ = false;
        }
    } else {
        precise_api_available_ = false;
    }
}

ClockError ClockAdjuster::EnablePrivilege() {
    // 获取当前进程令牌
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY,
                          &hToken)) {
        SetLastError("Failed to open process token");
        return ClockError::PrivilegeEnableFailed;
    }

    // 查找 SE_SYSTEMTIME_NAME 特权
    LUID luid;
    // SE_SYSTEMTIME_NAME 的实际值为 "SeSystemtimePrivilege"
    // 使用宽字符版本 L"SeSystemtimePrivilege"
    if (!LookupPrivilegeValueW(nullptr, L"SeSystemtimePrivilege", &luid)) {
        CloseHandle(hToken);
        SetLastError("Failed to lookup privilege value");
        return ClockError::PrivilegeEnableFailed;
    }

    // 启用特权
    TOKEN_PRIVILEGES tp;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    if (!AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), nullptr, nullptr)) {
        CloseHandle(hToken);
        SetLastError("Failed to adjust token privileges");
        return ClockError::PrivilegeEnableFailed;
    }

    // 检查是否成功启用（某些情况下 AdjustTokenPrivileges 返回 TRUE 但特权未启用）
    DWORD returnLength = 0;
    if (!GetTokenInformation(hToken, TokenPrivileges, nullptr, 0, &returnLength)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            CloseHandle(hToken);
            SetLastError("Failed to get token information size");
            return ClockError::PrivilegeEnableFailed;
        }
    }

    // 分配足够的内存获取特权信息
    std::vector<char> buffer(returnLength);
    PTOKEN_PRIVILEGES pPrivs = reinterpret_cast<PTOKEN_PRIVILEGES>(buffer.data());

    if (!GetTokenInformation(hToken, TokenPrivileges, pPrivs, returnLength, &returnLength)) {
        CloseHandle(hToken);
        SetLastError("Failed to get token information");
        return ClockError::PrivilegeEnableFailed;
    }

    // 检查 SE_SYSTEMTIME_NAME 是否已启用
    bool enabled = false;
    for (DWORD i = 0; i < pPrivs->PrivilegeCount; ++i) {
        if (pPrivs->Privileges[i].Luid.LowPart == luid.LowPart &&
            pPrivs->Privileges[i].Luid.HighPart == luid.HighPart) {
            if (pPrivs->Privileges[i].Attributes & SE_PRIVILEGE_ENABLED) {
                enabled = true;
            }
            break;
        }
    }

    CloseHandle(hToken);

    if (!enabled) {
        SetLastError("Privilege not enabled (need administrator rights)");
        return ClockError::PrivilegeNotEnabled;
    }

    privilege_enabled_ = true;
    return ClockError::Success;
}

ClockError ClockAdjuster::AdjustStep(double offset_seconds) {
    if (!privilege_enabled_) {
        SetLastError("Privilege not enabled, call EnablePrivilege() first");
        return ClockError::PrivilegeNotEnabled;
    }

    if (std::abs(offset_seconds) < std::numeric_limits<double>::epsilon()) {
        // 偏差为零，无需调整
        return ClockError::Success;
    }

    // 使用 SetSystemTime 进行步进调整
    return DoStepAdjustment(offset_seconds);
}

ClockError ClockAdjuster::AdjustSlew(double offset_seconds, double duration_seconds) {
    if (!privilege_enabled_) {
        SetLastError("Privilege not enabled, call EnablePrivilege() first");
        return ClockError::PrivilegeNotEnabled;
    }

    if (std::abs(offset_seconds) < std::numeric_limits<double>::epsilon()) {
        // 偏差为零，停止调整
        return StopAdjustment();
    }

    // 验证收敛时间
    if (duration_seconds < kMinConvergenceTime) {
        duration_seconds = kMinConvergenceTime;
    } else if (duration_seconds > kMaxConvergenceTime) {
        duration_seconds = kMaxConvergenceTime;
    }

    return DoSlewAdjustment(offset_seconds, duration_seconds);
}

ClockError ClockAdjuster::AdjustMicroStep(double offset_seconds) {
    if (!privilege_enabled_) {
        SetLastError("Privilege not enabled, call EnablePrivilege() first");
        return ClockError::PrivilegeNotEnabled;
    }

    if (std::abs(offset_seconds) < std::numeric_limits<double>::epsilon()) {
        return ClockError::Success;
    }

    // 计算微步大小：不超过最大微步（100μs），也不超过剩余偏差的一半
    double step_size = std::min(kMaxMicroStepSize, std::abs(offset_seconds) / 2.0);

    // 确保微步方向正确：offset > 0 表示系统慢了，需要增加时间（正调整）
    if (offset_seconds < 0) {
        step_size = -step_size;
    }

    std::cout << "[ClockAdjuster] MicroStep adjustment:" << std::endl;
    std::cout << "  Offset: " << std::fixed << std::setprecision(9) 
              << offset_seconds << " seconds" << std::endl;
    std::cout << "  Step size: " << step_size * 1000000.0 << " μs" << std::endl;

    // 使用 Step 调整执行微步
    return DoStepAdjustment(step_size);
}

double ClockAdjuster::CalculateFrequencyAdjustment(double offset_seconds,
                                                    double duration_seconds) {
    if (duration_seconds <= 0.0) {
        return 0.0;
    }

    // 公式：frequency_ppm = offset / duration * 1e6
    // offset > 0 表示系统时钟慢了，需要加快时钟（正频率）
    double freq_ppm = offset_seconds / duration_seconds * 1e6;

    // 限制在允许范围内
    if (freq_ppm > kMaxFrequencyAdjustment) {
        freq_ppm = kMaxFrequencyAdjustment;
    } else if (freq_ppm < -kMaxFrequencyAdjustment) {
        freq_ppm = -kMaxFrequencyAdjustment;
    }

    return freq_ppm;
}

AdjustDecision ClockAdjuster::DetermineStrategy(double offset_seconds) {
    AdjustDecision decision;

    decision.target_offset_seconds = offset_seconds;

    double abs_offset = std::abs(offset_seconds);

    if (abs_offset > kStepModeThreshold) {
        // 大偏差（>128ms）：使用 Step 模式立即修正
        decision.strategy = AdjustStrategy::Step;
        decision.step_offset_seconds = offset_seconds;
        decision.convergence_time_seconds = 0.0;
        decision.frequency_ppm = 0.0;
        decision.micro_step_size_seconds = 0.0;
    } else if (abs_offset > kMicroStepThreshold) {
        // 中等偏差（1ms ~ 128ms）：使用 Slew 模式平滑调整
        decision.strategy = AdjustStrategy::Slew;
        decision.step_offset_seconds = 0.0;

        // 根据偏差大小动态调整收敛时间
        if (abs_offset < 0.01) {
            // 偏差 < 10ms，快速收敛
            decision.convergence_time_seconds = kMinConvergenceTime;
        } else if (abs_offset < 0.1) {
            // 偏差 < 100ms，中等收敛
            decision.convergence_time_seconds = 500.0;
        } else {
            // 偏差 <= 128ms，慢速收敛
            decision.convergence_time_seconds = kDefaultConvergenceTime;
        }

        decision.frequency_ppm = CalculateFrequencyAdjustment(
            offset_seconds, decision.convergence_time_seconds);
        decision.micro_step_size_seconds = 0.0;
    } else {
        // 小偏差（<1ms）：使用 MicroStep 模式精确调整
        decision.strategy = AdjustStrategy::MicroStep;
        decision.step_offset_seconds = 0.0;
        decision.convergence_time_seconds = 0.0;
        decision.frequency_ppm = 0.0;

        // 计算微步大小：不超过最大微步，也不超过剩余偏差的一半
        decision.micro_step_size_seconds = std::min(
            kMaxMicroStepSize,
            abs_offset / 2.0
        );

        // 确保微步方向正确：offset > 0 表示系统慢了，需要正调整
        if (offset_seconds < 0) {
            decision.micro_step_size_seconds = -decision.micro_step_size_seconds;
        }
    }

    return decision;
}

ClockError ClockAdjuster::StopAdjustment() {
    if (!privilege_enabled_) {
        SetLastError("Privilege not enabled, call EnablePrivilege() first");
        return ClockError::PrivilegeNotEnabled;
    }

    BOOL result = FALSE;
    DWORD last_error = 0;

    if (precise_api_available_) {
        // 使用精确 API 恢复正常时钟频率
        // 参数说明：
        //   dwTimeAdjustment = 0: 无额外调整（恢复基准周期）
        //   bTimeAdjustmentDisabled = TRUE: 禁用时间调整，恢复正常频率
        result = set_system_time_adjustment_precise_(0, TRUE);
        if (!result) {
            last_error = GetLastError();
        }
    } else {
        // 使用传统 API 恢复正常时钟频率
        // 参数说明：
        //   dwTimeAdjustment = 0: 无额外调整
        //   bTimeAdjustmentDisabled = TRUE: 禁用时间调整，恢复正常频率
        result = SetSystemTimeAdjustment(0, TRUE);
        if (!result) {
            last_error = GetLastError();
        }
    }

    if (!result) {
        std::ostringstream oss;
        if (precise_api_available_) {
            oss << "SetSystemTimeAdjustmentPrecise failed, error=" << last_error;
        } else {
            oss << "SetSystemTimeAdjustment failed, error=" << last_error;
        }
        SetLastError(oss.str());
        return ClockError::SetTimeAdjustmentFailed;
    }

    // 更新状态
    clock_status_.is_adjusting = false;
    clock_status_.frequency_ppm = 0.0;
    clock_status_.adjustment_progress = 0.0;
    clock_status_.remaining_offset_seconds = 0.0;

    return ClockError::Success;
}

ClockError ClockAdjuster::DoStepAdjustment(double offset_seconds) {
    uint64_t current_filetime = GetCurrentTimeAsFileTime();

    int64_t adjustment_ns = static_cast<int64_t>(offset_seconds * 1e7);
    uint64_t new_filetime = static_cast<uint64_t>(
        static_cast<int64_t>(current_filetime) + adjustment_ns
    );

    SYSTEMTIME st;
    FILETIME ft;
    ft.dwLowDateTime = static_cast<DWORD>(new_filetime & 0xFFFFFFFF);
    ft.dwHighDateTime = static_cast<DWORD>((new_filetime >> 32) & 0xFFFFFFFF);

    if (!FileTimeToSystemTime(&ft, &st)) {
        DWORD err = GetLastError();
        std::ostringstream oss;
        oss << "FileTimeToSystemTime failed, error=" << err;
        SetLastError(oss.str());
        return ClockError::SetSystemTimeFailed;
    }

    std::ostringstream debug_ss;
    debug_ss << "[ClockAdjuster] Step adjustment details:" << std::endl;
    debug_ss << "  Current FILETIME: " << current_filetime << std::endl;
    debug_ss << "  Target FILETIME: " << new_filetime << std::endl;
    debug_ss << "  Adjustment: " << adjustment_ns << " (100ns units) = " 
             << (adjustment_ns / 10000000.0) << " seconds" << std::endl;
    debug_ss << "  Target time: " << st.wYear << "-" << st.wMonth << "-" << st.wDay 
             << " " << st.wHour << ":" << st.wMinute << ":" << st.wSecond 
             << "." << st.wMilliseconds << " UTC" << std::endl;

    FILE* debug_fp = fopen("C:\\ProgramData\\MDNTP\\debug_step.txt", "a");
    if (debug_fp) {
        fprintf(debug_fp, "%s", debug_ss.str().c_str());
        fclose(debug_fp);
    }

    ClockError err = SetSystemTime(st);
    if (err != ClockError::Success) {
        debug_ss.str("");
        debug_ss << "[ClockAdjuster] Step adjustment FAILED: " << ErrorToString(err) 
                 << ", last error: " << last_error_str_ << std::endl;

        FILE* fp = fopen("C:\\ProgramData\\MDNTP\\debug_step.txt", "a");
        if (fp) {
            fprintf(fp, "%s", debug_ss.str().c_str());
            fclose(fp);
        }
        return err;
    }

    uint64_t after_filetime = GetCurrentTimeAsFileTime();
    int64_t diff = static_cast<int64_t>(after_filetime - current_filetime);

    debug_ss.str("");
    debug_ss << "[ClockAdjuster] Step adjustment SUCCEEDED" << std::endl;
    debug_ss << "  Actual time change: " << diff << " (100ns units) = " 
             << (diff / 10000000.0) << " seconds" << std::endl;

    FILE* fp = fopen("C:\\ProgramData\\MDNTP\\debug_step.txt", "a");
    if (fp) {
        fprintf(fp, "%s", debug_ss.str().c_str());
        fclose(fp);
    }

    // 关键！调整成功后重新校准 QPC → FILETIME 基准
    // 否则下次查询时 QpcToFileTime 会计算出错误的值
    TimeUtil::Reinitialize();

    debug_ss.str("");
    debug_ss << "[ClockAdjuster] QPC基准已重新校准" << std::endl;
    fp = fopen("C:\\ProgramData\\MDNTP\\debug_step.txt", "a");
    if (fp) {
        fprintf(fp, "%s", debug_ss.str().c_str());
        fclose(fp);
    }

    clock_status_.is_adjusting = false;
    clock_status_.frequency_ppm = 0.0;
    clock_status_.adjustment_progress = 1.0;
    clock_status_.remaining_offset_seconds = 0.0;
    clock_status_.last_adjustment_time = after_filetime;

    return ClockError::Success;
}

ClockError ClockAdjuster::DoSlewAdjustment(double offset_seconds, double duration_seconds) {
    // 【安全检查】记录调整前的系统时间
    uint64_t time_before = GetCurrentTimeAsFileTime();

    // 计算频率调整（ppm）
    double freq_ppm = CalculateFrequencyAdjustment(offset_seconds, duration_seconds);

    // 【安全限制】强制限制频率调整在 ±500ppm 范围内
    if (freq_ppm > kMaxFrequencyAdjustment) {
        freq_ppm = kMaxFrequencyAdjustment;
    } else if (freq_ppm < -kMaxFrequencyAdjustment) {
        freq_ppm = -kMaxFrequencyAdjustment;
    }

    if (std::abs(freq_ppm) < kMinFrequencyGranularity) {
        // 频率调整太小，无需调整
        return StopAdjustment();
    }

    // 计算时间调整量（100ns 单位）
    // Windows API 期望的参数：
    //   dwTimeAdjustment: 每个时钟周期的时钟增量（100ns 单位）
    //   bTimeAdjustmentDisabled: FALSE 启用调整
    //
    // 【重要修正】SetSystemTimeAdjustment 的 dwTimeAdjustment 参数含义：
    // - 它是每个时钟中断的时钟增量（tick），不是额外调整量！
    // - 正确公式：dwTimeAdjustment = base_increment + adjustment
    // - 或者：dwTimeAdjustment = timeIncrement * (1 + freq_ppm / 1e6)
    //
    // 注意：SetSystemTimeAdjustmentPrecise 的参数含义不同：
    // - SetSystemTimeAdjustmentPrecise: 总调整量（单位 100ns）
    // - SetSystemTimeAdjustment: 每个时钟中断的增量（单位 100ns）

    BOOL result = FALSE;
    DWORD last_error = 0;

    // 【日志】输出调整参数
    std::cout << "[ClockAdjuster] Slew adjustment parameters:" << std::endl;
    std::cout << "  Offset: " << std::fixed << std::setprecision(6) 
              << offset_seconds << " seconds" << std::endl;
    std::cout << "  Duration: " << duration_seconds << " seconds" << std::endl;
    std::cout << "  Frequency: " << freq_ppm << " ppm" << std::endl;

    // 【重要】对于 Slew 调整，使用传统 API (SetSystemTimeAdjustment)
    // 原因：SetSystemTimeAdjustmentPrecise 的负数参数处理机制不确定，
    //       而传统 API 通过调整 dwTimeAdjustment 增量值的方式更明确可靠
    //       精确 API 主要用于需要更大调整范围的场景

    // 获取系统时钟中断周期
    DWORD timeAdjustment = 0;
    DWORD timeIncrement = 0;
    BOOL timeAdjustmentDisabled = FALSE;

    if (!GetSystemTimeAdjustment(&timeAdjustment, &timeIncrement, &timeAdjustmentDisabled)) {
        DWORD err = GetLastError();
        std::ostringstream oss;
        oss << "GetSystemTimeAdjustment failed, error=" << err;
        SetLastError(oss.str());
        return ClockError::SetTimeAdjustmentFailed;
    }

    std::cout << "  Base timeIncrement: " << timeIncrement 
              << " (100ns units) = " << (timeIncrement / 10000.0) << " ms" << std::endl;

    // 【关键】计算调整后的时钟增量
    // 公式：dwTimeAdjustment = timeIncrement + adjustment_per_interrupt
    //       adjustment_per_interrupt = timeIncrement * freq_ppm / 1e6
    //
    // 时钟调整方向说明：
    //   offset > 0 → 系统慢 → 需要加快 → freq_ppm > 0 → 增量增加
    //   offset < 0 → 系统快 → 需要减慢 → freq_ppm < 0 → 增量减少
    //
    // 示例（系统快 58ms）：
    //   offset = -0.058s, duration = 500s
    //   freq_ppm = -0.058 / 500 * 1e6 = -116 ppm
    //   adjustment_per_interrupt = 156250 * (-116) / 1e6 ≈ -18
    //   dwTimeAdjustment = 156250 + (-18) = 156232
    //   结果：每个中断增量减少，时钟减慢 ✓

    double adjustment_per_interrupt = static_cast<double>(timeIncrement) * freq_ppm / 1e6;
    double new_time_increment = static_cast<double>(timeIncrement) + adjustment_per_interrupt;

    // 【安全限制】确保新的时钟增量在合理范围内
    const double kMinIncrementRatio = 0.5;
    const double kMaxIncrementRatio = 1.5;
    double min_increment = static_cast<double>(timeIncrement) * kMinIncrementRatio;
    double max_increment = static_cast<double>(timeIncrement) * kMaxIncrementRatio;

    if (new_time_increment < min_increment) {
        std::cout << "[ClockAdjuster] WARNING: New increment too small, clamping to minimum" << std::endl;
        new_time_increment = min_increment;
    } else if (new_time_increment > max_increment) {
        std::cout << "[ClockAdjuster] WARNING: New increment too large, clamping to maximum" << std::endl;
        new_time_increment = max_increment;
    }

    DWORD dwTimeAdjustment = static_cast<DWORD>(new_time_increment);

    std::cout << "  Adjustment per interrupt: " << adjustment_per_interrupt << std::endl;
    std::cout << "  New dwTimeAdjustment: " << dwTimeAdjustment 
              << " (100ns units) = " << (dwTimeAdjustment / 10000.0) << " ms" << std::endl;
    std::cout << "  Expected effect: Clock will run " 
              << (freq_ppm > 0 ? "faster" : "slower") 
              << " by " << std::abs(freq_ppm) << " ppm" << std::endl;

    // 使用传统 API 进行调整
    result = SetSystemTimeAdjustment(dwTimeAdjustment, FALSE);

    if (!result) {
        last_error = GetLastError();
    }
    if (!result) {
        std::ostringstream oss;
        oss << "SetSystemTimeAdjustment failed, error=" << last_error;
        SetLastError(oss.str());
        return ClockError::SetTimeAdjustmentFailed;
    }

    // 【验证】检查调整后的系统时间是否发生跳跃
    uint64_t time_after = GetCurrentTimeAsFileTime();
    int64_t time_diff = static_cast<int64_t>(time_after - time_before);
    double time_diff_seconds = static_cast<double>(time_diff) / 1e7;

    std::cout << "  Time before adjustment: " << time_before << std::endl;
    std::cout << "  Time after adjustment: " << time_after << std::endl;
    std::cout << "  Time difference: " << time_diff_seconds << " seconds" << std::endl;

    // 【安全验证】如果时间跳跃超过 1 秒，说明调整出错
    const double kMaxAllowedJump = 1.0; // 1 秒
    if (std::abs(time_diff_seconds) > kMaxAllowedJump) {
        std::ostringstream oss;
        oss << "CRITICAL ERROR: Time jumped by " << time_diff_seconds 
            << " seconds during Slew adjustment! This indicates a bug in the adjustment calculation.";
        SetLastError(oss.str());

        // 立即停止调整，恢复正常时钟频率
        StopAdjustment();

        return ClockError::UnknownError;
    }

    // 更新状态
    clock_status_.is_adjusting = true;
    clock_status_.frequency_ppm = freq_ppm;
    clock_status_.adjustment_progress = 0.0;
    clock_status_.remaining_offset_seconds = offset_seconds;
    clock_status_.current_offset_seconds = offset_seconds;
    clock_status_.adjustment_start_time = GetCurrentTimeAsFileTime();
    clock_status_.last_adjustment_time = clock_status_.adjustment_start_time;

    std::cout << "[ClockAdjuster] Slew adjustment started successfully" << std::endl;

    return ClockError::Success;
}

uint64_t ClockAdjuster::GetCurrentTimeAsFileTime() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

ClockError ClockAdjuster::SetSystemTime(const SYSTEMTIME& st) {
    if (!::SetSystemTime(&st)) {
        DWORD err = GetLastError();
        std::ostringstream oss;
        oss << "SetSystemTime failed, error=" << err;
        SetLastError(oss.str());
        return ClockError::SetSystemTimeFailed;
    }
    return ClockError::Success;
}

std::string ClockAdjuster::ErrorToString(ClockError err) {
    switch (err) {
        case ClockError::Success:
            return "Success";
        case ClockError::PrivilegeNotEnabled:
            return "Privilege not enabled";
        case ClockError::PrivilegeEnableFailed:
            return "Failed to enable privilege";
        case ClockError::SetSystemTimeFailed:
            return "SetSystemTime failed";
        case ClockError::SetTimeAdjustmentFailed:
            return "SetSystemTimeAdjustment failed";
        case ClockError::InvalidParameter:
            return "Invalid parameter";
        case ClockError::SystemApiNotAvailable:
            return "System API not available";
        case ClockError::GetCurrentTimeFailed:
            return "Failed to get current time";
        case ClockError::UnknownError:
        default:
            return "Unknown error";
    }
}

} // namespace mdntp