/**
 * @file clock_adjuster.h
 * @brief Windows 系统时钟调整模块 - 头文件
 *
 * 实现 Windows 平台的高精度时钟调整功能，支持两种调整策略：
 *   - Step 模式：立即跳跃调整（适用于大偏差 >100ms）
 *   - Slew 模式：平滑渐进调整（适用于小偏差）
 *
 * 技术要点：
 *   - 使用 SE_SYSTEMTIME_NAME 特权进行时钟调整
 *   - Step 模式：SetSystemTime / SetSystemTimeAdjustment
 *   - Slew 模式：SetSystemTimeAdjustmentPrecise (Windows 10+)
 *   - 频率调整单位：ppm (parts per million，百万分之一)
 */

#ifndef MDNTP_CLOCK_ADJUSTER_H
#define MDNTP_CLOCK_ADJUSTER_H

#define NOMINMAX
#define _WINSOCKAPI_
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <winsock2.h>

#include <cstdint>
#include <string>
#include <sstream>
#include <iomanip>

namespace mdntp {

// ============================================================================
// 常量定义
// ============================================================================

/// Step 模式的阈值（秒），偏差超过此值使用 Step 模式
/// 安全阈值：128ms（参考 Chrony 默认 3s）
constexpr double kStepModeThreshold = 0.128;  // 128ms

/// 微步模式的阈值（秒），偏差在 0~1ms 之间使用微步调整
constexpr double kMicroStepThreshold = 0.001;  // 1ms

/// 微步调整的最大单次调整量（秒），避免时间跳跃对应用程序造成影响
constexpr double kMaxMicroStepSize = 0.0001;  // 100μs

/// 最大频率调整（ppm），Windows 限制约为 ±500ppm
constexpr double kMaxFrequencyAdjustment = 500.0;

/// 最小频率调整粒度（ppm）
constexpr double kMinFrequencyGranularity = 0.001;

/// 默认收敛时间（秒）
constexpr double kDefaultConvergenceTime = 1000.0;

/// 最小收敛时间（秒）
constexpr double kMinConvergenceTime = 100.0;

/// 最大收敛时间（秒）
constexpr double kMaxConvergenceTime = 3600.0;

// ============================================================================
// 数据结构
// ============================================================================

/**
 * @brief 调整策略类型
 */
enum class AdjustStrategy {
    Step,        ///< 立即跳跃调整（偏差 > 128ms）
    Slew,        ///< 平滑渐进调整（偏差 1ms ~ 128ms）
    MicroStep    ///< 微步调整（偏差 < 1ms，每次调整 < 100μs）
};

/**
 * @brief 时钟状态
 */
struct ClockStatus {
    double current_offset_seconds;     ///< 当前时钟偏差（秒）
    double frequency_ppm;              ///< 当前频率调整（ppm）
    bool is_adjusting;                 ///< 是否正在调整
    double adjustment_progress;        ///< 调整进度（0.0 - 1.0）
    double remaining_offset_seconds;   ///< 剩余偏差（秒）
    uint64_t last_adjustment_time;     ///< 上次调整时间（FILETIME）
    uint64_t adjustment_start_time;    ///< 调整开始时间（FILETIME）

    /// 默认构造
    ClockStatus();

    /// 转换为字符串（调试用）
    std::string ToString() const;
};

/**
 * @brief 调整决策
 */
struct AdjustDecision {
    AdjustStrategy strategy;            ///< 调整策略
    double target_offset_seconds;       ///< 目标偏差（秒）
    double convergence_time_seconds;    ///< 收敛时间（秒）
    double frequency_ppm;               ///< 频率调整（ppm）
    double step_offset_seconds;         ///< Step 模式的跳跃量（秒）
    double micro_step_size_seconds;     ///< 微步模式的单次调整量（秒）

    /// 默认构造
    AdjustDecision();

    /// 转换为字符串（调试用）
    std::string ToString() const;
};

/**
 * @brief 时钟调整错误码
 */
enum class ClockError {
    Success = 0,
    PrivilegeNotEnabled,        ///< 特权未启用
    PrivilegeEnableFailed,      ///< 特权启用失败
    SetSystemTimeFailed,        ///< SetSystemTime 调用失败
    SetTimeAdjustmentFailed,    ///< SetSystemTimeAdjustment 调用失败
    InvalidParameter,           ///< 无效参数
    SystemApiNotAvailable,      ///< 系统API不可用
    GetCurrentTimeFailed,       ///< 获取当前时间失败
    UnknownError                ///< 未知错误
};

// ============================================================================
// 时钟调整器类
// ============================================================================

/**
 * @brief Windows 系统时钟调整器
 *
 * 封装 Windows API 提供高精度时钟调整功能：
 *   - 权限管理（SE_SYSTEMTIME_NAME 特权）
 *   - Step 模式：立即跳跃调整
 *   - Slew 模式：平滑渐进调整
 */
class ClockAdjuster {
public:
    /**
     * @brief 构造函数
     */
    ClockAdjuster();

    /**
     * @brief 析构函数
     */
    ~ClockAdjuster();

    /**
     * @brief 启用系统时间调整特权
     *
     * 必须以管理员身份运行，否则会失败。
     *
     * @return ClockError::Success 成功
     *         ClockError::PrivilegeEnableFailed 启用失败
     */
    ClockError EnablePrivilege();

    /**
     * @brief 检查是否已启用特权
     */
    bool IsPrivilegeEnabled() const { return privilege_enabled_; }

    /**
     * @brief 步进调整（立即跳跃）
     *
     * 适用于大偏差（>100ms）的立即调整。
     *
     * @param offset_seconds 时钟偏差（秒），正数表示系统时钟快了
     * @return ClockError 错误码
     */
    ClockError AdjustStep(double offset_seconds);

    /**
     * @brief 平滑调整（渐进式）
     *
     * 适用于小偏差的平滑调整，在指定时间内逐渐修正时钟。
     *
     * @param offset_seconds 时钟偏差（秒），正数表示系统时钟快了
     * @param duration_seconds 收敛时间（秒）
     * @return ClockError 错误码
     */
    ClockError AdjustSlew(double offset_seconds, double duration_seconds);

    /**
     * @brief 微步调整
     *
     * 适用于亚毫秒级偏差的精确调整，每次调整不超过 100μs，避免时间跳跃。
     *
     * @param offset_seconds 时钟偏差（秒），正数表示系统时钟快了
     * @return ClockError 错误码
     */
    ClockError AdjustMicroStep(double offset_seconds);

    /**
     * @brief 计算频率调整（ppm）
     *
     * 根据偏差和收敛时间计算所需的频率调整量。
     * 公式：frequency_ppm = -offset / duration * 1e6
     *
     * @param offset_seconds 时钟偏差（秒）
     * @param duration_seconds 收敛时间（秒）
     * @return 频率调整量（ppm）
     */
    double CalculateFrequencyAdjustment(double offset_seconds, double duration_seconds);

    /**
     * @brief 获取当前时钟状态
     */
    ClockStatus GetClockStatus() const { return clock_status_; }

    /**
     * @brief 根据偏差大小决定调整策略
     *
     * @param offset_seconds 时钟偏差（秒）
     * @return 调整决策
     */
    AdjustDecision DetermineStrategy(double offset_seconds);

    /**
     * @brief 检查系统是否支持 SetSystemTimeAdjustmentPrecise API
     *
     * SetSystemTimeAdjustmentPrecise 是 Windows 10 版本 1607+ 才有的 API。
     *
     * @return true 支持
     *         false 不支持（需要降级到 SetSystemTimeAdjustment）
     */
    bool IsPreciseApiAvailable() const { return precise_api_available_; }

    /**
     * @brief 获取最后一次错误描述
     */
    std::string GetLastErrorString() const { return last_error_str_; }

    /**
     * @brief 错误码转字符串
     */
    static std::string ErrorToString(ClockError err);

    /**
     * @brief 停止所有时钟调整
     *
     * 恢复系统时钟到正常频率（0 ppm 调整）。
     *
     * @return ClockError 错误码
     */
    ClockError StopAdjustment();

private:
    /**
     * @brief 初始化系统 API
     */
    void InitializeApi();

    /**
     * @brief 检测 SetSystemTimeAdjustmentPrecise API 是否可用
     */
    void DetectPreciseApi();

    /**
     * @brief 执行步进调整（使用 SetSystemTime）
     */
    ClockError DoStepAdjustment(double offset_seconds);

    /**
     * @brief 执行平滑调整（使用 SetSystemTimeAdjustmentPrecise 或 SetSystemTimeAdjustment）
     */
    ClockError DoSlewAdjustment(double offset_seconds, double duration_seconds);

    /**
     * @brief 获取当前系统时间（FILETIME）
     */
    uint64_t GetCurrentTimeAsFileTime();

    /**
     * @brief 设置错误信息
     */
    void SetLastError(const std::string& err) { last_error_str_ = err; }

    /**
     * @brief 设置系统时间
     */
    ClockError SetSystemTime(const SYSTEMTIME& st);

    // 成员变量
    bool privilege_enabled_;              ///< 特权是否已启用
    bool precise_api_available_;          ///< SetSystemTimeAdjustmentPrecise 是否可用
    ClockStatus clock_status_;            ///< 当前时钟状态
    std::string last_error_str_;          ///< 最后一次错误信息

    // 动态加载的 API 函数指针
    typedef BOOL (WINAPI *SetSystemTimeAdjustmentPrecise_t)(
        DWORD64 dwTimeAdjustment,
        BOOL bTimeAdjustmentDisabled
    );
    SetSystemTimeAdjustmentPrecise_t set_system_time_adjustment_precise_;
};

} // namespace mdntp

#endif // MDNTP_CLOCK_ADJUSTER_H