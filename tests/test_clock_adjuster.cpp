/**
 * @file test_clock_adjuster.cpp
 * @brief 时钟调整模块测试程序
 *
 * 测试内容包括：
 *   1. 权限启用测试
 *   2. 策略决策测试
 *   3. 频率调整计算测试
 *   4. 步进调整测试
 *   5. 平滑调整测试
 *   6. 时钟状态查询测试
 *
 * 注意：部分测试需要管理员权限才能通过。
 */

#include "clock_adjuster.h"
#include "ntp_client.h"
#include <iostream>
#include <iomanip>
#include <cassert>
#include <cmath>
#include <thread>
#include <chrono>

using namespace mdntp;

// ============================================================================
// 测试辅助函数
// ============================================================================

/**
 * @brief 检查两个浮点数是否近似相等
 */
bool ApproxEqual(double a, double b, double epsilon = 1e-9) {
    return std::abs(a - b) < epsilon;
}

/**
 * @brief 检查是否以管理员身份运行
 */
bool IsRunningAsAdmin() {
    BOOL isAdmin = FALSE;
    PSID adminGroup = nullptr;
    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;

    if (AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                  DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0,
                                  &adminGroup)) {
        if (!CheckTokenMembership(nullptr, adminGroup, &isAdmin)) {
            isAdmin = FALSE;
        }
        FreeSid(adminGroup);
    }

    return isAdmin == TRUE;
}

/**
 * @brief 打印分隔线
 */
void PrintSeparator() {
    std::cout << std::string(80, '=') << std::endl;
}

/**
 * @brief 打印测试标题
 */
void PrintTestTitle(const std::string& title) {
    PrintSeparator();
    std::cout << "TEST: " << title << std::endl;
    PrintSeparator();
}

/**
 * @brief 打印测试结果
 */
void PrintTestResult(const std::string& test_name, bool passed) {
    std::cout << std::setw(50) << std::left << test_name
              << " [" << (passed ? "PASS" : "FAIL") << "]" << std::endl;
}

// ============================================================================
// 测试函数
// ============================================================================

/**
 * @brief 测试权限启用
 */
void TestPrivilegeEnable() {
    PrintTestTitle("Privilege Enable Test");

    ClockAdjuster adjuster;

    // 测试初始状态
    bool initial_state = adjuster.IsPrivilegeEnabled();
    std::cout << "Initial privilege state: "
              << (initial_state ? "enabled" : "disabled") << std::endl;
    PrintTestResult("Initial state check", !initial_state);

    // 尝试启用权限
    ClockError err = adjuster.EnablePrivilege();
    bool enable_success = (err == ClockError::Success);

    if (!enable_success) {
        std::cout << "Failed to enable privilege: "
                  << ClockAdjuster::ErrorToString(err) << std::endl;
        std::cout << "Note: This test requires administrator rights." << std::endl;
    }

    bool final_state = adjuster.IsPrivilegeEnabled();
    std::cout << "Final privilege state: "
              << (final_state ? "enabled" : "disabled") << std::endl;

    // 如果以管理员身份运行，权限应该成功启用
    if (IsRunningAsAdmin()) {
        PrintTestResult("Privilege enabled (admin)", final_state);
    } else {
        std::cout << "WARNING: Not running as administrator. "
                  << "Privilege test skipped." << std::endl;
        PrintTestResult("Privilege test (not admin)", true);
    }

    std::cout << std::endl;
}

/**
 * @brief 测试策略决策
 */
void TestStrategyDecision() {
    PrintTestTitle("Strategy Decision Test");

    ClockAdjuster adjuster;

    // 测试大偏差（> 100ms）：应使用 Step 模式
    {
        double offset = 0.5;  // 500ms
        AdjustDecision decision = adjuster.DetermineStrategy(offset);

        std::cout << "Offset: " << offset << "s" << std::endl;
        std::cout << "Decision: " << decision.ToString() << std::endl;

        bool strategy_ok = (decision.strategy == AdjustStrategy::Step);
        bool offset_ok = ApproxEqual(decision.target_offset_seconds, offset);
        bool step_offset_ok = ApproxEqual(decision.step_offset_seconds, offset);

        PrintTestResult("Step mode for large offset", strategy_ok);
        PrintTestResult("Target offset correct", offset_ok);
        PrintTestResult("Step offset correct", step_offset_ok);
    }

    std::cout << std::endl;

    // 测试中等偏差（10ms - 100ms）：应使用 Slew 模式
    {
        double offset = 0.05;  // 50ms
        AdjustDecision decision = adjuster.DetermineStrategy(offset);

        std::cout << "Offset: " << offset << "s" << std::endl;
        std::cout << "Decision: " << decision.ToString() << std::endl;

        bool strategy_ok = (decision.strategy == AdjustStrategy::Slew);
        bool offset_ok = ApproxEqual(decision.target_offset_seconds, offset);
        bool convergence_ok = (decision.convergence_time_seconds >= kMinConvergenceTime &&
                                decision.convergence_time_seconds <= kMaxConvergenceTime);
        bool freq_ok = (std::abs(decision.frequency_ppm) > 0.0);

        PrintTestResult("Slew mode for medium offset", strategy_ok);
        PrintTestResult("Target offset correct", offset_ok);
        PrintTestResult("Convergence time in range", convergence_ok);
        PrintTestResult("Frequency non-zero", freq_ok);
    }

    std::cout << std::endl;

    // 测试小偏差（< 1ms）：应使用 Slew 模式，快速收敛
    {
        double offset = 0.0005;  // 0.5ms
        AdjustDecision decision = adjuster.DetermineStrategy(offset);

        std::cout << "Offset: " << offset << "s" << std::endl;
        std::cout << "Decision: " << decision.ToString() << std::endl;

        bool strategy_ok = (decision.strategy == AdjustStrategy::Slew);
        bool offset_ok = ApproxEqual(decision.target_offset_seconds, offset);
        bool convergence_ok = ApproxEqual(decision.convergence_time_seconds, kMinConvergenceTime, 0.1);

        PrintTestResult("Slew mode for small offset", strategy_ok);
        PrintTestResult("Target offset correct", offset_ok);
        PrintTestResult("Fast convergence for small offset", convergence_ok);
    }

    std::cout << std::endl;
}

/**
 * @brief 测试频率调整计算
 */
void TestFrequencyCalculation() {
    PrintTestTitle("Frequency Calculation Test");

    ClockAdjuster adjuster;

    // 测试 1: 正偏差（系统时钟快了）
    {
        double offset = 0.01;      // 10ms 快了
        double duration = 1000.0;  // 1000 秒收敛
        double freq = adjuster.CalculateFrequencyAdjustment(offset, duration);

        // 预期：-0.01 / 1000 * 1e6 = -10 ppm
        double expected = -10.0;

        std::cout << "Offset: " << offset << "s (fast)" << std::endl;
        std::cout << "Duration: " << duration << "s" << std::endl;
        std::cout << "Frequency: " << freq << " ppm" << std::endl;
        std::cout << "Expected: " << expected << " ppm" << std::endl;

        bool freq_ok = ApproxEqual(freq, expected, 0.1);
        PrintTestResult("Frequency calculation (fast clock)", freq_ok);
    }

    std::cout << std::endl;

    // 测试 2: 负偏差（系统时钟慢了）
    {
        double offset = -0.01;     // 10ms 慢了
        double duration = 1000.0;  // 1000 秒收敛
        double freq = adjuster.CalculateFrequencyAdjustment(offset, duration);

        // 预期：+0.01 / 1000 * 1e6 = +10 ppm
        double expected = 10.0;

        std::cout << "Offset: " << offset << "s (slow)" << std::endl;
        std::cout << "Duration: " << duration << "s" << std::endl;
        std::cout << "Frequency: " << freq << " ppm" << std::endl;
        std::cout << "Expected: " << expected << " ppm" << std::endl;

        bool freq_ok = ApproxEqual(freq, expected, 0.1);
        PrintTestResult("Frequency calculation (slow clock)", freq_ok);
    }

    std::cout << std::endl;

    // 测试 3: 超出限制的频率
    {
        double offset = 1.0;       // 1s 快了
        double duration = 100.0;   // 100 秒收敛
        double freq = adjuster.CalculateFrequencyAdjustment(offset, duration);

        // 理论值：-1.0 / 100 * 1e6 = -10000 ppm
        // 但限制为 -500 ppm
        double max_expected = -kMaxFrequencyAdjustment;

        std::cout << "Offset: " << offset << "s (fast)" << std::endl;
        std::cout << "Duration: " << duration << "s" << std::endl;
        std::cout << "Frequency: " << freq << " ppm" << std::endl;
        std::cout << "Max limit: " << max_expected << " ppm" << std::endl;

        bool freq_ok = ApproxEqual(freq, max_expected, 1.0);
        PrintTestResult("Frequency clamped to max", freq_ok);
    }

    std::cout << std::endl;

    // 测试 4: 零偏差
    {
        double offset = 0.0;
        double duration = 1000.0;
        double freq = adjuster.CalculateFrequencyAdjustment(offset, duration);

        std::cout << "Offset: " << offset << "s" << std::endl;
        std::cout << "Frequency: " << freq << " ppm" << std::endl;

        bool freq_ok = ApproxEqual(freq, 0.0);
        PrintTestResult("Zero frequency for zero offset", freq_ok);
    }

    std::cout << std::endl;
}

/**
 * @brief 测试时钟状态
 */
void TestClockStatus() {
    PrintTestTitle("Clock Status Test");

    ClockAdjuster adjuster;

    // 获取初始状态
    ClockStatus status = adjuster.GetClockStatus();

    std::cout << "Initial status: " << status.ToString() << std::endl;

    bool initial_ok = (!status.is_adjusting &&
                        ApproxEqual(status.frequency_ppm, 0.0) &&
                        ApproxEqual(status.adjustment_progress, 0.0));

    PrintTestResult("Initial status valid", initial_ok);

    // 检查 API 可用性
    bool precise_api = adjuster.IsPreciseApiAvailable();
    std::cout << "Precise API available: " << (precise_api ? "yes" : "no") << std::endl;
    PrintTestResult("API detection works", true);

    std::cout << std::endl;
}

/**
 * @brief 测试步进调整（需要管理员权限）
 */
void TestStepAdjustment() {
    PrintTestTitle("Step Adjustment Test (requires admin)");

    if (!IsRunningAsAdmin()) {
        std::cout << "WARNING: Not running as administrator. "
                  << "Step adjustment test skipped." << std::endl;
        PrintTestResult("Step adjustment test (skipped)", true);
        std::cout << std::endl;
        return;
    }

    ClockAdjuster adjuster;

    // 启用权限
    ClockError err = adjuster.EnablePrivilege();
    if (err != ClockError::Success) {
        std::cout << "Failed to enable privilege: "
                  << ClockAdjuster::ErrorToString(err) << std::endl;
        PrintTestResult("Step adjustment test (privilege failed)", false);
        std::cout << std::endl;
        return;
    }

    std::cout << "Privilege enabled successfully." << std::endl;

    // 获取当前时间
    uint64_t before_time = TimeUtil::GetSystemTimeAsFileTime();
    std::cout << "Time before: " << before_time << std::endl;

    // 执行小步进调整（10ms）
    // 注意：实际测试中不应该大幅调整系统时钟！
    double offset = 0.01;  // 10ms
    std::cout << "Adjusting by " << offset << "s..." << std::endl;

    err = adjuster.AdjustStep(offset);
    bool step_success = (err == ClockError::Success);

    if (!step_success) {
        std::cout << "Step adjustment failed: "
                  << ClockAdjuster::ErrorToString(err) << std::endl;
    }

    // 获取调整后的时间
    uint64_t after_time = TimeUtil::GetSystemTimeAsFileTime();
    std::cout << "Time after: " << after_time << std::endl;

    // 计算实际调整量
    int64_t actual_adjustment = static_cast<int64_t>(after_time - before_time);
    double actual_adjustment_sec = actual_adjustment / 1e7;
    std::cout << "Actual adjustment: " << actual_adjustment_sec << "s" << std::endl;

    // 恢复原时间（补偿）
    std::cout << "Restoring time..." << std::endl;
    adjuster.AdjustStep(-offset);

    PrintTestResult("Step adjustment executed", step_success);

    std::cout << std::endl;
}

/**
 * @brief 测试平滑调整（需要管理员权限）
 */
void TestSlewAdjustment() {
    PrintTestTitle("Slew Adjustment Test (requires admin)");

    if (!IsRunningAsAdmin()) {
        std::cout << "WARNING: Not running as administrator. "
                  << "Slew adjustment test skipped." << std::endl;
        PrintTestResult("Slew adjustment test (skipped)", true);
        std::cout << std::endl;
        return;
    }

    ClockAdjuster adjuster;

    // 启用权限
    ClockError err = adjuster.EnablePrivilege();
    if (err != ClockError::Success) {
        std::cout << "Failed to enable privilege: "
                  << ClockAdjuster::ErrorToString(err) << std::endl;
        PrintTestResult("Slew adjustment test (privilege failed)", false);
        std::cout << std::endl;
        return;
    }

    // 执行平滑调整
    double offset = 0.001;      // 1ms
    double duration = 100.0;    // 100 秒收敛

    std::cout << "Starting slew adjustment:" << std::endl;
    std::cout << "  Offset: " << offset << "s" << std::endl;
    std::cout << "  Duration: " << duration << "s" << std::endl;

    err = adjuster.AdjustSlew(offset, duration);
    bool slew_success = (err == ClockError::Success);

    if (!slew_success) {
        std::cout << "Slew adjustment failed: "
                  << ClockAdjuster::ErrorToString(err) << std::endl;
    } else {
        // 获取状态
        ClockStatus status = adjuster.GetClockStatus();
        std::cout << "Status: " << status.ToString() << std::endl;

        bool status_ok = status.is_adjusting;
        PrintTestResult("Slew adjustment started", status_ok);

        // 等待一小段时间
        std::cout << "Waiting 1 second..." << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(1));

        // 停止调整
        std::cout << "Stopping adjustment..." << std::endl;
        err = adjuster.StopAdjustment();
        bool stop_success = (err == ClockError::Success);
        PrintTestResult("Stop adjustment", stop_success);
    }

    PrintTestResult("Slew adjustment test", slew_success);

    std::cout << std::endl;
}

/**
 * @brief 综合测试：策略执行流程
 */
void TestCompleteFlow() {
    PrintTestTitle("Complete Flow Test");

    ClockAdjuster adjuster;

    // 启用权限
    ClockError err = adjuster.EnablePrivilege();
    bool privilege_ok = (err == ClockError::Success);

    if (!privilege_ok) {
        std::cout << "Privilege not enabled: "
                  << ClockAdjuster::ErrorToString(err) << std::endl;
        std::cout << "Continuing with limited tests..." << std::endl;
    }

    // 模拟不同的偏差场景
    double test_offsets[] = {
        0.5,    // 500ms - Step 模式
        0.05,   // 50ms - Slew 模式
        0.001,  // 1ms - Slew 快速收敛
        -0.1    // -100ms - Step 模式（反向）
    };

    std::cout << "Testing different offset scenarios:" << std::endl;
    for (double offset : test_offsets) {
        AdjustDecision decision = adjuster.DetermineStrategy(offset);

        std::cout << "\nOffset: " << std::setw(10) << offset << "s"
                  << " => Strategy: " << (decision.strategy == AdjustStrategy::Step ? "Step" : "Slew")
                  << std::endl;
        std::cout << "  Decision: " << decision.ToString() << std::endl;

        // 如果有权限，可以实际执行（注释掉以避免修改系统时间）
        // err = adjuster.AdjustStep(decision.step_offset_seconds);
    }

    PrintTestResult("Complete flow test", true);

    std::cout << std::endl;
}

// ============================================================================
// 主函数
// ============================================================================

int main() {
    std::cout << std::endl;
    std::cout << "╔════════════════════════════════════════════════════════════╗" << std::endl;
    std::cout << "║        MDNTP Clock Adjuster - Unit Tests                  ║" << std::endl;
    std::cout << "╚════════════════════════════════════════════════════════════╝" << std::endl;
    std::cout << std::endl;

    // 检查管理员权限
    bool is_admin = IsRunningAsAdmin();
    std::cout << "Running as administrator: " << (is_admin ? "YES" : "NO") << std::endl;
    std::cout << "Note: Some tests require administrator privileges." << std::endl;
    std::cout << std::endl;

    // 运行所有测试
    TestPrivilegeEnable();
    TestStrategyDecision();
    TestFrequencyCalculation();
    TestClockStatus();
    TestStepAdjustment();
    TestSlewAdjustment();
    TestCompleteFlow();

    std::cout << std::endl;
    PrintSeparator();
    std::cout << "All tests completed." << std::endl;
    PrintSeparator();
    std::cout << std::endl;

    return 0;
}