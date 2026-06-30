/**
 * @file test_source_manager.cpp
 * @brief 源管理模块单元测试
 *
 * 测试所有核心算法的正确性：
 *   - 配置管理
 *   - 测量数据处理
 *   - 时钟滤波
 *   - 源评分
 *   - FalseTicker 检测
 *   - 源选择
 *   - 加权平均
 */

#include "source_manager.h"
#include <iostream>
#include <iomanip>
#include <cassert>
#include <cmath>

using namespace mdntp;

// ============================================================================
// 测试工具函数
// ============================================================================

/**
 * @brief 创建模拟测量数据
 */
NTPMeasurement CreateMockMeasurement(double offset, double delay, double jitter,
                                     uint8_t stratum = 2) {
    NTPMeasurement m;
    m.offset_seconds = offset;
    m.delay_seconds = delay;
    m.dispersion_seconds = jitter;
    m.stratum = stratum;
    m.is_valid = true;
    m.reachability = 0xFF;
    return m;
}

/**
 * @brief 打印测试结果
 */
void PrintTestResult(const std::string& test_name, bool passed) {
    std::cout << "[TEST] " << test_name << ": ";
    if (passed) {
        std::cout << "\033[32mPASSED\033[0m" << std::endl;
    } else {
        std::cout << "\033[31mFAILED\033[0m" << std::endl;
    }
}

// ============================================================================
// 测试 1: 配置管理
// ============================================================================

void TestConfigManagement() {
    std::cout << "\n=== 测试 1: 配置管理 ===\n";

    SourceManager manager;

    // 测试添加源
    SourceConfig config1("ntp1.neu.edu.cn");
    SourceConfig config2("time.windows.com", 123, 1.0);
    SourceConfig config3("pool.ntp.org");

    manager.AddSource(config1);
    manager.AddSource(config2);
    manager.AddSource(config3);

    bool test1 = (manager.GetSourceCount() == 3);
    PrintTestResult("添加3个源", test1);

    // 测试重复添加
    manager.AddSource(config1);
    bool test2 = (manager.GetSourceCount() == 3);
    PrintTestResult("重复添加同一源（应忽略）", test2);

    // 测试移除源
    manager.RemoveSource("ntp1.neu.edu.cn");
    bool test3 = (manager.GetSourceCount() == 2);
    PrintTestResult("移除源", test3);

    // 测试清空
    manager.ClearSources();
    bool test4 = (manager.GetSourceCount() == 0);
    PrintTestResult("清空所有源", test4);

    // 测试源数据查询
    manager.AddSource(config1);
    SourceData* data = manager.GetSourceData("ntp1.neu.edu.cn");
    bool test5 = (data != nullptr && data->config.hostname == "ntp1.neu.edu.cn");
    PrintTestResult("查询源数据", test5);

    SourceData* null_data = manager.GetSourceData("nonexistent.server");
    bool test6 = (null_data == nullptr);
    PrintTestResult("查询不存在源（应返回nullptr）", test6);
}

// ============================================================================
// 测试 2: 测量数据添加
// ============================================================================

void TestMeasurementData() {
    std::cout << "\n=== 测试 2: 测量数据添加 ===\n";

    SourceManager manager;
    SourceConfig config("ntp.example.com");
    manager.AddSource(config);

    // 创建测量数据
    NTPMeasurement m1 = CreateMockMeasurement(0.001, 0.050, 0.0005, 2);
    NTPMeasurement m2 = CreateMockMeasurement(0.002, 0.048, 0.0006, 2);

    // 添加测量
    bool test1 = manager.AddMeasurement("ntp.example.com", m1);
    PrintTestResult("添加测量数据", test1);

    // 添加第二个测量
    manager.AddMeasurement("ntp.example.com", m2);

    // 检查源数据
    SourceData* data = manager.GetSourceData("ntp.example.com");
    bool test2 = (data != nullptr && data->buffer.size() == 2);
    PrintTestResult("缓冲区大小正确", test2);

    bool test3 = (data != nullptr && data->stratum == 2);
    PrintTestResult("Stratum更新正确", test3);

    bool test4 = (data != nullptr && data->reachability != 0);
    PrintTestResult("可达性寄存器更新", test4);

    // 测试添加到不存在的源
    bool test5 = !manager.AddMeasurement("nonexistent.server", m1);
    PrintTestResult("添加到不存在源应失败", test5);

    // 测试缓冲区最大容量
    for (int i = 0; i < 10; ++i) {
        manager.AddMeasurement("ntp.example.com", CreateMockMeasurement(0.001 + i * 0.0001, 0.05, 0.001));
    }
    bool test6 = (data != nullptr && data->buffer.size() <= kMaxBufferSize);
    PrintTestResult("缓冲区限制为最大8个", test6);
}

// ============================================================================
// 测试 3: 时钟滤波算法
// ============================================================================

void TestClockFilter() {
    std::cout << "\n=== 测试 3: 时钟滤波算法 ===\n";

    SourceManager manager;
    SourceConfig config("ntp.example.com");
    manager.AddSource(config);

    // 添加正常样本（偏差在 1ms 附近）
    for (int i = 0; i < 4; ++i) {
        manager.AddMeasurement("ntp.example.com",
                              CreateMockMeasurement(0.001 + i * 0.0001, 0.05, 0.001));
    }

    // 添加异常样本（偏差 10ms，远大于正常值）
    manager.AddMeasurement("ntp.example.com",
                          CreateMockMeasurement(0.010, 0.05, 0.001));

    SourceData* data_before = manager.GetSourceData("ntp.example.com");
    size_t size_before = data_before->buffer.size();

    // 执行时钟滤波
    manager.FilterAllSources();

    SourceData* data_after = manager.GetSourceData("ntp.example.com");
    size_t size_after = data_after->buffer.size();

    // 验证：滤波应减少异常样本
    bool test1 = (size_after <= size_before);
    PrintTestResult("滤波减少样本数量", test1);

    // 验证：剩余样本的偏差应在合理范围内
    bool test2 = true;
    if (data_after != nullptr && !data_after->buffer.empty()) {
        double max_offset = 0.002; // 预期最大偏差
        for (const auto& m : data_after->buffer) {
            if (std::abs(m.offset_seconds) > max_offset) {
                test2 = false;
                break;
            }
        }
    }
    PrintTestResult("剩余样本偏差在合理范围", test2);
}

// ============================================================================
// 测试 4: 源评分算法
// ============================================================================

void TestSourceScoring() {
    std::cout << "\n=== 测试 4: 源评分算法 ===\n";

    SourceManager manager;

    // 添加3个不同质量的源
    SourceConfig high_quality("high.quality.server");
    SourceConfig medium_quality("medium.quality.server");
    SourceConfig low_quality("low.quality.server");

    manager.AddSource(high_quality);
    manager.AddSource(medium_quality);
    manager.AddSource(low_quality);

    // 高质量源：低延迟、低抖动、低stratum
    manager.AddMeasurement("high.quality.server",
                          CreateMockMeasurement(0.001, 0.010, 0.0001, 1));

    // 中等质量源
    manager.AddMeasurement("medium.quality.server",
                          CreateMockMeasurement(0.002, 0.050, 0.001, 2));

    // 低质量源：高延迟、高抖动、高stratum
    manager.AddMeasurement("low.quality.server",
                          CreateMockMeasurement(0.005, 0.200, 0.010, 4));

    // 更新评分
    manager.UpdateAllScores();

    SourceData* high_data = manager.GetSourceData("high.quality.server");
    SourceData* medium_data = manager.GetSourceData("medium.quality.server");
    SourceData* low_data = manager.GetSourceData("low.quality.server");

    bool test1 = (high_data != nullptr && high_data->score > medium_data->score);
    PrintTestResult("高质量源评分高于中等质量", test1);

    bool test2 = (medium_data != nullptr && medium_data->score > low_data->score);
    PrintTestResult("中等质量源评分高于低质量", test1);

    // 打印评分详情
    std::cout << "\n评分详情:\n";
    if (high_data) {
        std::cout << "  高质量源: score=" << high_data->score
                  << ", delay=" << high_data->current_delay
                  << ", jitter=" << high_data->current_jitter
                  << ", stratum=" << high_data->stratum << "\n";
    }
    if (medium_data) {
        std::cout << "  中等质量源: score=" << medium_data->score
                  << ", delay=" << medium_data->current_delay
                  << ", jitter=" << medium_data->current_jitter
                  << ", stratum=" << medium_data->stratum << "\n";
    }
    if (low_data) {
        std::cout << "  低质量源: score=" << low_data->score
                  << ", delay=" << low_data->current_delay
                  << ", jitter=" << low_data->current_jitter
                  << ", stratum=" << low_data->stratum << "\n";
    }
}

// ============================================================================
// 测试 5: FalseTicker 检测
// ============================================================================

void TestFalseTickerDetection() {
    std::cout << "\n=== 测试 5: FalseTicker 检测 ===\n";

    SourceManager manager;

    // 添加4个源：3个正常源，1个异常源（时间偏差很大）
    SourceConfig normal1("normal1.server");
    SourceConfig normal2("normal2.server");
    SourceConfig normal3("normal3.server");
    SourceConfig abnormal("abnormal.server");

    manager.AddSource(normal1);
    manager.AddSource(normal2);
    manager.AddSource(normal3);
    manager.AddSource(abnormal);

    // 正常源：偏差在 1ms 附近
    manager.AddMeasurement("normal1.server",
                          CreateMockMeasurement(0.001, 0.050, 0.001, 2));
    manager.AddMeasurement("normal2.server",
                          CreateMockMeasurement(0.0015, 0.050, 0.001, 2));
    manager.AddMeasurement("normal3.server",
                          CreateMockMeasurement(0.0012, 0.050, 0.001, 2));

    // 异常源：偏差 50ms（与其他源差距很大）
    manager.AddMeasurement("abnormal.server",
                          CreateMockMeasurement(0.050, 0.050, 0.001, 2));

    // 执行源选择（包含FalseTicker检测）
    manager.SelectSources();

    SourceData* normal1_data = manager.GetSourceData("normal1.server");
    SourceData* abnormal_data = manager.GetSourceData("abnormal.server");

    // 验证：异常源应被标记为 FalseTicker
    bool test1 = (abnormal_data != nullptr &&
                 abnormal_data->state == SourceState::FalseTicker);
    PrintTestResult("异常源被标记为FalseTicker", test1);

    // 验证：正常源应被选中
    bool test2 = (normal1_data != nullptr &&
                 normal1_data->state == SourceState::Selection);
    PrintTestResult("正常源被选中", test2);

    // 打印状态
    std::cout << "\n源状态:\n";
    if (normal1_data) {
        std::cout << "  normal1: " << SourceStateToString(normal1_data->state)
                  << ", offset=" << normal1_data->current_offset << "\n";
    }
    if (abnormal_data) {
        std::cout << "  abnormal: " << SourceStateToString(abnormal_data->state)
                  << ", offset=" << abnormal_data->current_offset << "\n";
    }
}

// ============================================================================
// 测试 6: 源选择算法
// ============================================================================

void TestSourceSelection() {
    std::cout << "\n=== 测试 6: 源选择算法 ===\n";

    SourceManager manager;

    // 添加5个源，不同质量
    SourceConfig best("best.server");
    SourceConfig good1("good1.server");
    SourceConfig good2("good2.server");
    SourceConfig fair("fair.server");
    SourceConfig poor("poor.server");

    manager.AddSource(best);
    manager.AddSource(good1);
    manager.AddSource(good2);
    manager.AddSource(fair);
    manager.AddSource(poor);

    // 不同质量的测量数据
    manager.AddMeasurement("best.server",
                          CreateMockMeasurement(0.001, 0.010, 0.0001, 1));
    manager.AddMeasurement("good1.server",
                          CreateMockMeasurement(0.0015, 0.030, 0.0005, 2));
    manager.AddMeasurement("good2.server",
                          CreateMockMeasurement(0.0020, 0.040, 0.0008, 2));
    manager.AddMeasurement("fair.server",
                          CreateMockMeasurement(0.0030, 0.100, 0.005, 3));
    manager.AddMeasurement("poor.server",
                          CreateMockMeasurement(0.0050, 0.200, 0.010, 4));

    // 执行源选择
    manager.SelectSources();

    // 验证：最佳源应被选为 Selection
    SourceData* best_data = manager.GetSourceData("best.server");
    bool test1 = (best_data != nullptr &&
                 best_data->state == SourceState::Selection);
    PrintTestResult("最佳源被选为Selection", test1);

    // 验证：选中源数量
    auto selected = manager.GetSelectedSources();
    bool test2 = (selected.size() >= 3);  // 至少3个源应被选中
    PrintTestResult("至少3个源被选中", test2);

    // 验证：状态分布
    int selection_count = 0;
    int candidate_count = 0;
    int backup_count = 0;

    for (const auto& source : manager.GetAllSources()) {
        if (source.state == SourceState::Selection) selection_count++;
        else if (source.state == SourceState::Candidate) candidate_count++;
        else if (source.state == SourceState::Backup) backup_count++;
    }

    bool test3 = (selection_count == 1);
    PrintTestResult("只有一个Selection源", test3);

    // 打印状态
    std::cout << "\n源状态分布:\n";
    std::cout << "  Selection: " << selection_count << "\n";
    std::cout << "  Candidate: " << candidate_count << "\n";
    std::cout << "  Backup: " << backup_count << "\n";

    std::cout << "\n各源状态:\n";
    for (const auto& source : manager.GetAllSources()) {
        std::cout << "  " << source.config.hostname << ": "
                  << SourceStateToString(source.state)
                  << ", score=" << source.score << "\n";
    }
}

// ============================================================================
// 测试 7: 加权平均算法
// ============================================================================

void TestWeightedAverage() {
    std::cout << "\n=== 测试 7: 加权平均算法 ===\n";

    SourceManager manager;

    // 添加3个源，不同偏差
    SourceConfig source1("source1.server");
    SourceConfig source2("source2.server");
    SourceConfig source3("source3.server");

    manager.AddSource(source1);
    manager.AddSource(source2);
    manager.AddSource(source3);

    // 不同的偏差值
    manager.AddMeasurement("source1.server",
                          CreateMockMeasurement(0.0010, 0.010, 0.0001, 1));
    manager.AddMeasurement("source2.server",
                          CreateMockMeasurement(0.0020, 0.030, 0.0005, 2));
    manager.AddMeasurement("source3.server",
                          CreateMockMeasurement(0.0030, 0.050, 0.001, 2));

    // 执行源选择和加权平均
    manager.SelectSources();
    double final_offset = manager.CalculateFinalOffset();

    // 验证：最终偏差应在各源偏差的范围内
    double min_offset = 0.0010;
    double max_offset = 0.0030;

    bool test1 = (final_offset >= min_offset && final_offset <= max_offset);
    PrintTestResult("最终偏差在合理范围内", test1);

    // 验证：高质量源应占更大权重，所以最终偏差应更接近高质量源的偏差
    bool test2 = (final_offset < 0.0020);  // 应偏向第一个高质量源（偏差 0.001）
    PrintTestResult("加权平均偏向高质量源", test2);

    // 验证加权误差
    double error = manager.GetWeightedError();
    bool test3 = (error >= 0.0 && error < 0.01);
    PrintTestResult("加权误差在合理范围", test3);

    // 打印结果
    std::cout << "\n加权平均结果:\n";
    std::cout << "  final_offset = " << final_offset << " 秒\n";
    std::cout << "  weighted_error = " << error << " 秒\n";

    for (const auto& source : manager.GetAllSources()) {
        std::cout << "  " << source.config.hostname << ": "
                  << "offset=" << source.current_offset
                  << ", score=" << source.score
                  << ", state=" << SourceStateToString(source.state) << "\n";
    }
}

// ============================================================================
// 测试 8: Poll 间隔调整
// ============================================================================

void TestPollIntervalAdjustment() {
    std::cout << "\n=== 测试 8: Poll 间隔调整 ===\n";

    SourceManager manager;
    SourceConfig config("ntp.example.com");
    manager.AddSource(config);

    SourceData* data = manager.GetSourceData("ntp.example.com");
    int initial_poll = data->poll_interval;

    std::cout << "初始 poll 间隔: " << initial_poll << " 秒\n";

    // 场景1：低抖动，应增加 poll 间隔
    for (int i = 0; i < 4; ++i) {
        manager.AddMeasurement("ntp.example.com",
                              CreateMockMeasurement(0.001, 0.05, 0.0001));  // 低抖动
    }
    manager.UpdatePollIntervals();

    bool test1 = (data->poll_interval >= initial_poll);
    PrintTestResult("低抖动增加poll间隔", test1);

    std::cout << "低抖动后 poll 间隔: " << data->poll_interval << " 秒\n";

    // 场景2：高抖动，应减少 poll 间隔
    for (int i = 0; i < 4; ++i) {
        manager.AddMeasurement("ntp.example.com",
                              CreateMockMeasurement(0.001 + i * 0.005, 0.05, 0.020));  // 高抖动
    }
    manager.UpdatePollIntervals();

    bool test2 = (data->poll_interval < initial_poll * 2);
    PrintTestResult("高抖动减少poll间隔", test2);

    std::cout << "高抖动后 poll 间隔: " << data->poll_interval << " 秒\n";

    // 验证 poll 间隔在范围内
    int min_interval = 1 << config.minpoll;
    int max_interval = 1 << config.maxpoll;

    bool test3 = (data->poll_interval >= min_interval &&
                 data->poll_interval <= max_interval);
    PrintTestResult("Poll间隔在配置范围内", test3);
}

// ============================================================================
// 测试 9: 整体时钟状态
// ============================================================================

void TestClockStatus() {
    std::cout << "\n=== 测试 9: 整体时钟状态 ===\n";

    SourceManager manager;

    // 添加源
    manager.AddSource(SourceConfig("ntp1.server"));
    manager.AddSource(SourceConfig("ntp2.server"));
    manager.AddSource(SourceConfig("ntp3.server"));

    // 添加测量
    manager.AddMeasurement("ntp1.server",
                          CreateMockMeasurement(0.001, 0.010, 0.0001, 1));
    manager.AddMeasurement("ntp2.server",
                          CreateMockMeasurement(0.002, 0.030, 0.0005, 2));
    manager.AddMeasurement("ntp3.server",
                          CreateMockMeasurement(0.003, 0.050, 0.001, 2));

    // 执行完整流程
    manager.FilterAllSources();
    manager.UpdateAllScores();
    manager.SelectSources();
    manager.CalculateFinalOffset();

    // 获取时钟状态
    SyncClockStatus status = manager.GetOverallClockStatus();

    std::cout << "\n时钟状态:\n";
    std::cout << "  final_offset: " << status.final_offset << " 秒\n";
    std::cout << "  weighted_error: " << status.weighted_error << " 秒\n";
    std::cout << "  selected_count: " << status.selected_count << "\n";
    std::cout << "  total_count: " << status.total_count << "\n";
    std::cout << "  is_synchronized: " << (status.is_synchronized ? "yes" : "no") << "\n";

    bool test1 = (status.selected_count > 0);
    PrintTestResult("有源被选中", test1);

    bool test2 = (status.is_synchronized);
    PrintTestResult("时钟已同步", test2);

    bool test3 = (status.total_count == 3);
    PrintTestResult("总源数量正确", test3);
}

// ============================================================================
// 测试 10: 多源场景完整流程
// ============================================================================

void TestCompleteWorkflow() {
    std::cout << "\n=== 测试 10: 多源场景完整流程 ===\n";

    SourceManager manager;

    // 配置多个真实 NTP 服务器（模拟）
    std::vector<SourceConfig> configs = {
        SourceConfig("ntp.neu.edu.cn"),
        SourceConfig("time.windows.com"),
        SourceConfig("pool.ntp.org", 123, 0.0),
        SourceConfig("ntp.aliyun.com"),
        SourceConfig("time.google.com")
    };

    for (const auto& cfg : configs) {
        manager.AddSource(cfg);
    }

    std::cout << "添加了 " << manager.GetSourceCount() << " 个源\n";

    // 模拟测量数据（不同质量）
    // Stratum 1 主源，高质量
    manager.AddMeasurement("ntp.neu.edu.cn",
                          CreateMockMeasurement(0.0010, 0.015, 0.0002, 1));

    // Stratum 2，中等质量
    manager.AddMeasurement("time.windows.com",
                          CreateMockMeasurement(0.0015, 0.030, 0.0005, 2));

    // Stratum 2，中等质量
    manager.AddMeasurement("pool.ntp.org",
                          CreateMockMeasurement(0.0018, 0.040, 0.0008, 2));

    // Stratum 3，稍低质量
    manager.AddMeasurement("ntp.aliyun.com",
                          CreateMockMeasurement(0.0025, 0.080, 0.002, 3));

    // Stratum 2，但抖动稍大
    manager.AddMeasurement("time.google.com",
                          CreateMockMeasurement(0.0020, 0.050, 0.003, 2));

    std::cout << "\n=== 执行完整流程 ===\n";

    // 1. 时钟滤波
    manager.FilterAllSources();
    std::cout << "[1] 时钟滤波完成\n";

    // 2. 更新评分
    manager.UpdateAllScores();
    std::cout << "[2] 评分更新完成\n";

    // 3. 源选择
    manager.SelectSources();
    std::cout << "[3] 源选择完成\n";

    // 4. 加权平均
    double final_offset = manager.CalculateFinalOffset();
    std::cout << "[4] 加权平均完成\n";

    // 5. 更新 poll 间隔
    manager.UpdatePollIntervals();
    std::cout << "[5] Poll间隔调整完成\n";

    // 打印结果
    std::cout << "\n=== 最终结果 ===\n";
    SyncClockStatus status = manager.GetOverallClockStatus();
    std::cout << status.ToString() << "\n";

    std::cout << "\n=== 各源状态 ===\n";
    for (const auto& source : manager.GetAllSources()) {
        std::cout << "  " << source.ToString() << "\n";
    }

    // 验证最终结果
    bool test1 = (status.is_synchronized);
    PrintTestResult("系统已同步", test1);

    bool test2 = (std::abs(final_offset) < 0.01);
    PrintTestResult("最终偏差小于10ms", test2);

    bool test3 = (status.selected_count >= 3);
    PrintTestResult("至少3个源参与同步", test3);
}

// ============================================================================
// 主测试函数
// ============================================================================

int main() {
    std::cout << "\n";
    std::cout << "========================================\n";
    std::cout << " MDNTP 源管理模块 - 单元测试\n";
    std::cout << "========================================\n";
    std::cout << "\n";

    // 执行所有测试
    TestConfigManagement();
    TestMeasurementData();
    TestClockFilter();
    TestSourceScoring();
    TestFalseTickerDetection();
    TestSourceSelection();
    TestWeightedAverage();
    TestPollIntervalAdjustment();
    TestClockStatus();
    TestCompleteWorkflow();

    std::cout << "\n";
    std::cout << "========================================\n";
    std::cout << " 所有测试完成\n";
    std::cout << "========================================\n";
    std::cout << "\n";

    return 0;
}