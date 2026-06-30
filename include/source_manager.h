/**
 * @file source_manager.h
 * @brief NTP 源管理与调度模块 - 头文件
 *
 * 实现类似 Chrony 的多源筛选与加权平均算法，包括：
 *   - 时钟滤波（Clock Filter）
 *   - 源评分（Source Scoring）
 *   - FalseTicker 检测（一致性检验）
 *   - 源选择（Intersection 算法）
 *   - 加权平均（Weighted Average）
 */

#ifndef MDNTP_SOURCE_MANAGER_H
#define MDNTP_SOURCE_MANAGER_H

#include <string>
#include <vector>
#include <deque>
#include <cstdint>
#include <memory>
#include <mutex>
#include <algorithm>
#include <cmath>

// 包含 NTPMeasurement 定义
#include "ntp_client.h"

namespace mdntp {

// ============================================================================
// 常量定义
// ============================================================================

/// 测量缓冲区最大样本数
constexpr size_t kMaxBufferSize = 8;

/// 默认最小 poll 间隔（2^n 秒）
constexpr int kDefaultMinPoll = 4;   // 16 秒

/// 默认最大 poll 间隔（2^n 秒）
constexpr int kDefaultMaxPoll = 10;  // 1024 秒

/// 默认初始 poll 间隔（秒）
constexpr int kDefaultInitialPoll = 64;  // 64 秒

/// FalseTicker 检测阈值（倍数）
constexpr double kFalseTickerThreshold = 3.0;

/// 时钟滤波异常样本阈值（最小偏差的倍数）
constexpr double kFilterOutlierThreshold = 1.5;

/// 最小有效源数量
constexpr int kDefaultMinSources = 1;

// ============================================================================
// 源状态枚举
// ============================================================================

/**
 * @brief NTP 源状态
 */
enum class SourceState {
    Selection,     ///< 当前被选中用于同步
    Candidate,     ///< 候选源
    Backup,        ///< 备用源
    FalseTicker,   ///< 异常源（时间与其他源不一致）
    Unreachable,   ///< 不可达
    Unsynced       ///< 服务器未同步（Stratum 16）
};

/**
 * @brief 源状态转字符串
 */
inline std::string SourceStateToString(SourceState state) {
    switch (state) {
        case SourceState::Selection:   return "Selection";
        case SourceState::Candidate:  return "Candidate";
        case SourceState::Backup:     return "Backup";
        case SourceState::FalseTicker: return "FalseTicker";
        case SourceState::Unreachable: return "Unreachable";
        case SourceState::Unsynced:   return "Unsynced";
        default: return "Unknown";
    }
}

// ============================================================================
// 源配置结构
// ============================================================================

/**
 * @brief NTP 源配置
 */
struct SourceConfig {
    std::string hostname;      ///< NTP 服务器地址
    uint16_t port;            ///< 端口（默认123）
    double weight;            ///< 手动权重（可选，0 表示使用自动权重）
    int minpoll;              ///< 最小 poll 间隔（2^n 秒）
    int maxpoll;              ///< 最大 poll 间隔（2^n 秒）
    bool iburst;              ///< 是否启用 iburst 模式

    /// 默认构造
    SourceConfig()
        : port(kNtpDefaultPort)
        , weight(0.0)
        , minpoll(kDefaultMinPoll)
        , maxpoll(kDefaultMaxPoll)
        , iburst(false) {}

    /// 完整构造
    SourceConfig(const std::string& host,
                 uint16_t p = kNtpDefaultPort,
                 double w = 0.0,
                 int minp = kDefaultMinPoll,
                 int maxp = kDefaultMaxPoll,
                 bool ib = false)
        : hostname(host)
        , port(p)
        , weight(w)
        , minpoll(minp)
        , maxpoll(maxp)
        , iburst(ib) {}

    /// 转换为字符串（调试用）
    std::string ToString() const {
        return hostname + ":" + std::to_string(port);
    }
};

// ============================================================================
// 源运行数据
// ============================================================================

/**
 * @brief NTP 源运行数据
 *
 * 维护每个 NTP 源的状态、测量数据和统计信息。
 */
struct SourceData {
    SourceConfig config;       ///< 配置

    // 状态
    SourceState state;         ///< 当前状态
    double score;              ///< 综合评分

    // 测量数据
    std::deque<NTPMeasurement> buffer;  ///< 测量缓冲区（最多8个样本）
    double current_offset;     ///< 当前偏差（秒）
    double current_delay;      ///< 当前延迟（秒）
    double current_jitter;     ///< 当前抖动（RMS，秒）
    double current_dispersion; ///< 当前色散（秒）

    // 统计
    uint8_t stratum;           ///< 服务器层级
    uint8_t reachability;      ///< 可达性寄存器（8位）
    int poll_interval;         ///< 当前 poll 间隔（秒）
    uint64_t last_poll_time;   ///< 上次轮询时间（FILETIME）

    // 长期统计
    double rms_offset;         ///< 偏差 RMS（秒）
    int total_samples;         ///< 总样本数
    int valid_samples;         ///< 有效样本数

    /// 默认构造
    SourceData()
        : state(SourceState::Unreachable)
        , score(0.0)
        , current_offset(0.0)
        , current_delay(0.0)
        , current_jitter(0.0)
        , current_dispersion(0.0)
        , stratum(16)
        , reachability(0)
        , poll_interval(kDefaultInitialPoll)
        , last_poll_time(0)
        , rms_offset(0.0)
        , total_samples(0)
        , valid_samples(0) {}

    /// 从配置构造
    explicit SourceData(const SourceConfig& cfg)
        : config(cfg)
        , state(SourceState::Unreachable)
        , score(0.0)
        , current_offset(0.0)
        , current_delay(0.0)
        , current_jitter(0.0)
        , current_dispersion(0.0)
        , stratum(16)
        , reachability(0)
        , poll_interval(kDefaultInitialPoll)
        , last_poll_time(0)
        , rms_offset(0.0)
        , total_samples(0)
        , valid_samples(0) {}

    /// 检查源是否可达
    bool IsReachable() const {
        return reachability != 0;
    }

    /// 检查源是否有效（可用于同步）
    bool IsValid() const {
        return state == SourceState::Selection ||
               state == SourceState::Candidate ||
               state == SourceState::Backup;
    }

    /// 获取可达性计数（最近8次轮询的成功次数）
    int GetReachCount() const {
        int count = 0;
        uint8_t r = reachability;
        while (r) {
            count += (r & 1);
            r >>= 1;
        }
        return count;
    }

    /// 转换为字符串（调试用）
    std::string ToString() const {
        return config.hostname + " [" + SourceStateToString(state) +
               "] offset=" + std::to_string(current_offset) +
               " delay=" + std::to_string(current_delay) +
               " jitter=" + std::to_string(current_jitter) +
               " score=" + std::to_string(score);
    }
};

// ============================================================================
// 时钟状态结构
// ============================================================================

/**
 * @brief 整体时钟状态（用于源管理器）
 */
struct SyncClockStatus {
    double final_offset;       ///< 最终加权平均偏差（秒）
    double weighted_error;     ///< 加权误差估计（秒）
    int selected_count;        ///< 选中的源数量
    int total_count;           ///< 总源数量
    uint64_t last_update_time; ///< 最后更新时间（FILETIME）
    bool is_synchronized;      ///< 是否已同步

    /// 默认构造
    SyncClockStatus()
        : final_offset(0.0)
        , weighted_error(0.0)
        , selected_count(0)
        , total_count(0)
        , last_update_time(0)
        , is_synchronized(false) {}

    /// 转换为字符串
    std::string ToString() const {
        return "offset=" + std::to_string(final_offset) +
               " error=" + std::to_string(weighted_error) +
               " sources=" + std::to_string(selected_count) + "/" + std::to_string(total_count) +
               " sync=" + (is_synchronized ? "yes" : "no");
    }
};

// ============================================================================
// SourceManager 类
// ============================================================================

/**
 * @brief NTP 源管理器
 *
 * 实现类似 Chrony 的多源时间同步算法：
 *   1. 维护多个 NTP 源的配置和状态
 *   2. 对每个源的测量数据进行时钟滤波
 *   3. 对源进行评分和状态分类
 *   4. 检测并剔除 FalseTicker
 *   5. 对有效源进行加权平均计算最终偏差
 */
class SourceManager {
public:
    /**
     * @brief 构造函数
     */
    SourceManager();

    /**
     * @brief 析构函数
     */
    ~SourceManager();

    // ========================================================================
    // 配置管理
    // ========================================================================

    /**
     * @brief 添加 NTP 源
     * @param config 源配置
     */
    void AddSource(const SourceConfig& config);

    /**
     * @brief 移除 NTP 源
     * @param hostname 服务器地址
     */
    void RemoveSource(const std::string& hostname);

    /**
     * @brief 清空所有源
     */
    void ClearSources();

    /**
     * @brief 获取源数量
     * @return 当前配置的源数量
     */
    size_t GetSourceCount() const;

    /**
     * @brief 设置最小源数量
     * @param min_sources 最小源数量
     */
    void SetMinSources(int min_sources);

    /**
     * @brief 设置 poll 范围
     * @param minpoll 最小 poll 间隔（2^n 秒）
     * @param maxpoll 最大 poll 间隔（2^n 秒）
     */
    void SetPollRange(int minpoll, int maxpoll);

    // ========================================================================
    // 轮询调度
    // ========================================================================

    /**
     * @brief 轮询所有需要轮询的源
     *
     * 注意：此方法仅标记需要轮询的源，实际网络通信需在外部完成。
     *
     * @param current_time 当前时间（FILETIME）
     * @return 需要轮询的源列表（主机名）
     */
    std::vector<std::string> GetSourcesToPoll(uint64_t current_time);

    /**
     * @brief 判断指定源是否需要轮询
     * @param source 源数据
     * @param current_time 当前时间（FILETIME）
     * @return true 需要轮询
     */
    bool ShouldPoll(const SourceData& source, uint64_t current_time) const;

    /**
     * @brief 更新所有源的 poll 间隔
     *
     * 根据抖动动态调整 poll 间隔：
     *   - 抖动小 -> 增加 poll 间隔（降低频率）
     *   - 抖动大 -> 减少 poll 间隔（提高频率）
     */
    void UpdatePollIntervals();

    // ========================================================================
    // 数据处理
    // ========================================================================

    /**
     * @brief 添加测量结果
     * @param hostname 服务器地址
     * @param measurement 测量结果
     * @return true 成功添加
     */
    bool AddMeasurement(const std::string& hostname, const NTPMeasurement& measurement);

    /**
     * @brief 对所有源执行时钟滤波
     */
    void FilterAllSources();

    // ========================================================================
    // 源选择与评分
    // ========================================================================

    /**
     * @brief 更新所有源的评分
     */
    void UpdateAllScores();

    /**
     * @brief 执行源选择算法
     *
     * 步骤：
     *   1. 过滤不可达和未同步源
     *   2. 检测并剔除 FalseTicker
     *   3. 计算每个源的评分
     *   4. 按评分排序
     *   5. 选择评分最高的源作为主源（Selection）
     *   6. 其余高评分源作为候选（Candidate）
     *   7. 低评分源作为备用（Backup）
     */
    void SelectSources();

    /**
     * @brief 获取选中用于同步的源
     * @return 选中源列表（指针）
     */
    std::vector<SourceData*> GetSelectedSources();

    // ========================================================================
    // 加权平均
    // ========================================================================

    /**
     * @brief 计算最终加权平均偏差
     * @return 最终偏差（秒）
     */
    double CalculateFinalOffset();

    /**
     * @brief 获取加权误差
     * @return 加权误差（秒）
     */
    double GetWeightedError() const;

    // ========================================================================
    // 状态查询
    // ========================================================================

    /**
     * @brief 获取源数据
     * @param hostname 服务器地址
     * @return 源数据指针（不存在则返回 nullptr）
     */
    SourceData* GetSourceData(const std::string& hostname);

    /**
     * @brief 获取源数据（const 版本）
     * @param hostname 服务器地址
     * @return 源数据指针（不存在则返回 nullptr）
     */
    const SourceData* GetSourceData(const std::string& hostname) const;

    /**
     * @brief 获取源状态
     * @param hostname 服务器地址
     * @return 源状态
     */
    SourceState GetSourceState(const std::string& hostname) const;

    /**
     * @brief 获取整体时钟状态
     * @return 时钟状态
     */
    SyncClockStatus GetOverallClockStatus() const;

    /**
     * @brief 获取所有源数据
     * @return 源数据列表（const 引用）
     */
    const std::vector<SourceData>& GetAllSources() const { return sources_; }

private:
    // ========================================================================
    // 内部方法
    // ========================================================================

    /**
     * @brief 对单个源的测量缓冲区进行时钟滤波
     * @param source 源数据
     */
    void FilterSourceBuffer(SourceData& source);

    /**
     * @brief 计算单个源的评分
     * @param source 源数据
     * @return 评分（0.0 - 1.0）
     */
    double CalculateSourceScore(const SourceData& source) const;

    /**
     * @brief 检测是否为 FalseTicker
     * @param candidate 候选源
     * @param all_sources 所有源
     * @return true 是 FalseTicker
     */
    bool IsFalseTicker(const SourceData& candidate,
                       const std::vector<SourceData*>& all_sources) const;

    /**
     * @brief 计算源的权重
     * @param source 源数据
     * @return 权重
     */
    double CalculateWeight(const SourceData& source) const;

    /**
     * @brief 更新源的统计信息
     * @param source 源数据
     */
    void UpdateSourceStats(SourceData& source);

    /**
     * @brief 更新源的可达性
     * @param source 源数据
     * @param success 是否成功
     */
    void UpdateReachability(SourceData& source, bool success);

    /**
     * @brief 计算缓冲区的抖动（RMS）
     * @param buffer 测量缓冲区
     * @return 抖动（秒）
     */
    double CalculateJitter(const std::deque<NTPMeasurement>& buffer) const;

    /**
     * @brief 计算缓冲区的色散
     * @param buffer 测量缓冲区
     * @return 色散（秒）
     */
    double CalculateDispersion(const std::deque<NTPMeasurement>& buffer) const;

    // ========================================================================
    // 成员变量
    // ========================================================================

    std::vector<SourceData> sources_;          ///< 所有源数据
    std::vector<SourceData*> selected_sources_; ///< 选中的源（用于加权平均）
    int min_sources_;                            ///< 最小源数量
    double final_offset_;                        ///< 最终偏差
    double weighted_error_;                      ///< 加权误差
    mutable std::mutex mutex_;                   ///< 线程安全锁
};

} // namespace mdntp

#endif // MDNTP_SOURCE_MANAGER_H