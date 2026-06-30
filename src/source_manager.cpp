/**
 * @file source_manager.cpp
 * @brief NTP 源管理与调度模块 - 实现文件
 *
 * 实现类似 Chrony 的多源筛选与加权平均算法。
 */

// Windows头文件包含 - 必须在source_manager.h之前定义NOMINMAX
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "source_manager.h"
#include <iostream>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <algorithm>
#include <numeric>

namespace mdntp {

// ============================================================================
// 构造函数与析构函数
// ============================================================================

SourceManager::SourceManager()
    : min_sources_(kDefaultMinSources)
    , final_offset_(0.0)
    , weighted_error_(0.0) {
}

SourceManager::~SourceManager() {
}

// ============================================================================
// 配置管理
// ============================================================================

void SourceManager::AddSource(const SourceConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);

    // 检查是否已存在
    for (const auto& source : sources_) {
        if (source.config.hostname == config.hostname) {
            // 已存在，忽略
            return;
        }
    }

    // 添加新源
    sources_.emplace_back(config);
}

void SourceManager::RemoveSource(const std::string& hostname) {
    std::lock_guard<std::mutex> lock(mutex_);

    sources_.erase(
        std::remove_if(sources_.begin(), sources_.end(),
            [&hostname](const SourceData& s) {
                return s.config.hostname == hostname;
            }),
        sources_.end()
    );

    // 同时清理选中的源
    selected_sources_.erase(
        std::remove_if(selected_sources_.begin(), selected_sources_.end(),
            [&hostname](SourceData* s) {
                return s->config.hostname == hostname;
            }),
        selected_sources_.end()
    );
}

void SourceManager::ClearSources() {
    std::lock_guard<std::mutex> lock(mutex_);
    sources_.clear();
    selected_sources_.clear();
}

size_t SourceManager::GetSourceCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sources_.size();
}

void SourceManager::SetMinSources(int min_sources) {
    std::lock_guard<std::mutex> lock(mutex_);
    min_sources_ = std::max(1, min_sources);
}

void SourceManager::SetPollRange(int minpoll, int maxpoll) {
    std::lock_guard<std::mutex> lock(mutex_);

    for (auto& source : sources_) {
        source.config.minpoll = minpoll;
        source.config.maxpoll = maxpoll;

        // 调整当前 poll 间隔到范围内
        int min_interval = 1 << minpoll;
        int max_interval = 1 << maxpoll;
        source.poll_interval = std::max(min_interval,
                                        std::min(max_interval, source.poll_interval));
    }
}

// ============================================================================
// 轮询调度
// ============================================================================

std::vector<std::string> SourceManager::GetSourcesToPoll(uint64_t current_time) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> to_poll;

    for (const auto& source : sources_) {
        if (ShouldPoll(source, current_time)) {
            to_poll.push_back(source.config.hostname);
        }
    }

    return to_poll;
}

bool SourceManager::ShouldPoll(const SourceData& source, uint64_t current_time) const {
    // 如果从未轮询过，立即轮询
    if (source.last_poll_time == 0) {
        return true;
    }

    // 计算 FILETIME 间隔（100纳秒单位）到秒的转换
    uint64_t elapsed_100ns = current_time - source.last_poll_time;
    double elapsed_seconds = elapsed_100ns / 10000000.0;

    // iburst 模式：初始阶段快速轮询（每秒一次，共4次）
    if (source.config.iburst && source.total_samples < 4) {
        return elapsed_seconds >= 1.0;
    }

    // 常规轮询：检查是否到达 poll 间隔
    return elapsed_seconds >= source.poll_interval;
}

void SourceManager::UpdatePollIntervals() {
    std::lock_guard<std::mutex> lock(mutex_);

    for (auto& source : sources_) {
        int min_interval = 1 << source.config.minpoll;
        int max_interval = 1 << source.config.maxpoll;

        // 根据 jitter 调整 poll 间隔
        // Chrony 的策略：jitter 越小，poll 间隔越长
        double jitter_threshold_low = 0.001;   // 1ms
        double jitter_threshold_high = 0.010;  // 10ms

        if (source.current_jitter < jitter_threshold_low && source.valid_samples >= 4) {
            // 抖动很小，增加 poll 间隔
            source.poll_interval = std::min(max_interval, source.poll_interval * 2);
        } else if (source.current_jitter > jitter_threshold_high) {
            // 抖动很大，减少 poll 间隔
            source.poll_interval = std::max(min_interval, source.poll_interval / 2);
        }

        // 确保在范围内
        source.poll_interval = std::max(min_interval,
                                        std::min(max_interval, source.poll_interval));
    }
}

// ============================================================================
// 数据处理
// ============================================================================

bool SourceManager::AddMeasurement(const std::string& hostname,
                                   const NTPMeasurement& measurement) {
    std::lock_guard<std::mutex> lock(mutex_);

    // 查找源
    auto it = std::find_if(sources_.begin(), sources_.end(),
                          [&hostname](const SourceData& s) {
                              return s.config.hostname == hostname;
                          });

    if (it == sources_.end()) {
        return false;
    }

    SourceData& source = *it;

    // 更新可达性（左移一位，并设置最新位）
    source.reachability = (source.reachability << 1) | 1;

    // 添加测量到缓冲区
    source.buffer.push_back(measurement);
    if (source.buffer.size() > kMaxBufferSize) {
        source.buffer.pop_front();
    }

    // 更新统计信息
    source.total_samples++;
    source.valid_samples++;
    source.stratum = measurement.stratum;
    source.last_poll_time = TimeUtil::GetSystemTimeAsFileTime();

    // 更新当前测量值
    source.current_offset = measurement.offset_seconds;
    source.current_delay = measurement.delay_seconds;
    source.current_dispersion = measurement.dispersion_seconds;

    // 计算抖动
    source.current_jitter = CalculateJitter(source.buffer);

    // 如果之前状态是Unreachable或Unsynced，更新为待定状态
    // （后续通过SelectSources确定最终状态）
    if (source.state == SourceState::Unreachable) {
        source.state = SourceState::Candidate;  // 临时设置为Candidate
    }

    // 检查服务器是否同步
    if (source.stratum >= 16) {
        source.state = SourceState::Unsynced;
    }

    return true;
}

void SourceManager::FilterAllSources() {
    std::lock_guard<std::mutex> lock(mutex_);

    for (auto& source : sources_) {
        FilterSourceBuffer(source);
    }
}

// ============================================================================
// 源选择与评分
// ============================================================================

void SourceManager::UpdateAllScores() {
    std::lock_guard<std::mutex> lock(mutex_);

    for (auto& source : sources_) {
        source.score = CalculateSourceScore(source);
    }
}

void SourceManager::SelectSources() {
    std::lock_guard<std::mutex> lock(mutex_);

    // 清空之前的选中源
    selected_sources_.clear();

    // 1. 过滤不可达和未同步源
    std::vector<SourceData*> valid_sources;
    for (auto& source : sources_) {
        if (source.state == SourceState::Unreachable) {
            continue;
        }
        if (source.state == SourceState::Unsynced) {
            continue;
        }
        if (!source.IsReachable()) {
            continue;
        }
        if (source.buffer.empty()) {
            continue;
        }
        valid_sources.push_back(&source);
    }

    // 如果没有有效源，直接返回
    if (valid_sources.empty()) {
        return;
    }

    // 2. 检测并标记 FalseTicker
    for (auto* source : valid_sources) {
        if (IsFalseTicker(*source, valid_sources)) {
            source->state = SourceState::FalseTicker;
        }
    }

    // 3. 移除 FalseTicker
    valid_sources.erase(
        std::remove_if(valid_sources.begin(), valid_sources.end(),
            [](const SourceData* s) {
                return s->state == SourceState::FalseTicker;
            }),
        valid_sources.end()
    );

    // 再次检查是否有足够源
    if (valid_sources.empty()) {
        return;
    }

    // 4. 更新评分
    for (auto* source : valid_sources) {
        source->score = CalculateSourceScore(*source);
    }

    // 5. 按评分排序（降序）
    std::sort(valid_sources.begin(), valid_sources.end(),
        [](const SourceData* a, const SourceData* b) {
            return a->score > b->score;
        });

    // 6. 分类源
    // 第一个源作为 Selection
    valid_sources[0]->state = SourceState::Selection;
    selected_sources_.push_back(valid_sources[0]);

    // 其余源根据评分分类
    double top_score = valid_sources[0]->score;

    for (size_t i = 1; i < valid_sources.size(); ++i) {
        SourceData* source = valid_sources[i];

        // 评分在前50%的作为 Candidate，否则作为 Backup
        if (source->score > top_score * 0.7) {
            source->state = SourceState::Candidate;
            selected_sources_.push_back(source);
        } else {
            source->state = SourceState::Backup;
            // Backup 源也参与加权平均，但权重较低
            selected_sources_.push_back(source);
        }
    }
}

std::vector<SourceData*> SourceManager::GetSelectedSources() {
    std::lock_guard<std::mutex> lock(mutex_);
    return selected_sources_;
}

// ============================================================================
// 加权平均
// ============================================================================

double SourceManager::CalculateFinalOffset() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (selected_sources_.empty()) {
        final_offset_ = 0.0;
        weighted_error_ = 0.0;
        return final_offset_;
    }

    // 计算权重和加权平均
    double sum_weights = 0.0;
    double weighted_sum = 0.0;

    for (auto* source : selected_sources_) {
        double weight = CalculateWeight(*source);
        sum_weights += weight;
        weighted_sum += weight * source->current_offset;
    }

    if (sum_weights == 0.0) {
        final_offset_ = 0.0;
        weighted_error_ = 0.0;
        return final_offset_;
    }

    // 最终偏差
    final_offset_ = weighted_sum / sum_weights;

    // 计算加权误差
    double error_sum = 0.0;
    for (auto* source : selected_sources_) {
        double weight = CalculateWeight(*source);
        double error = std::abs(source->current_offset - final_offset_);
        error_sum += weight * error;
    }
    weighted_error_ = error_sum / sum_weights;

    return final_offset_;
}

double SourceManager::GetWeightedError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return weighted_error_;
}

// ============================================================================
// 状态查询
// ============================================================================

SourceData* SourceManager::GetSourceData(const std::string& hostname) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto it = std::find_if(sources_.begin(), sources_.end(),
                          [&hostname](const SourceData& s) {
                              return s.config.hostname == hostname;
                          });

    return (it != sources_.end()) ? &(*it) : nullptr;
}

const SourceData* SourceManager::GetSourceData(const std::string& hostname) const {
    std::lock_guard<std::mutex> lock(mutex_);

    auto it = std::find_if(sources_.begin(), sources_.end(),
                          [&hostname](const SourceData& s) {
                              return s.config.hostname == hostname;
                          });

    return (it != sources_.end()) ? &(*it) : nullptr;
}

SourceState SourceManager::GetSourceState(const std::string& hostname) const {
    const SourceData* data = GetSourceData(hostname);
    return (data != nullptr) ? data->state : SourceState::Unreachable;
}

SyncClockStatus SourceManager::GetOverallClockStatus() const {
    std::lock_guard<std::mutex> lock(mutex_);

    SyncClockStatus status;
    status.final_offset = final_offset_;
    status.weighted_error = weighted_error_;
    status.selected_count = static_cast<int>(selected_sources_.size());
    status.total_count = static_cast<int>(sources_.size());
    status.last_update_time = TimeUtil::GetSystemTimeAsFileTime();
    status.is_synchronized = (selected_sources_.size() >= static_cast<size_t>(min_sources_));

    return status;
}

// ============================================================================
// 内部方法 - 时钟滤波
// ============================================================================

void SourceManager::FilterSourceBuffer(SourceData& source) {
    if (source.buffer.empty()) {
        return;
    }

    // 如果只有一个样本，无需滤波
    if (source.buffer.size() == 1) {
        return;
    }

    // 计算偏差的最小值
    std::vector<double> offsets;
    offsets.reserve(source.buffer.size());
    for (const auto& m : source.buffer) {
        offsets.push_back(std::abs(m.offset_seconds));
    }

    std::sort(offsets.begin(), offsets.end());
    double min_offset = offsets[0];

    // 过滤异常样本：偏差超过最小偏差的 1.5 倍
    double threshold = min_offset * kFilterOutlierThreshold;

    std::deque<NTPMeasurement> filtered;
    for (const auto& m : source.buffer) {
        if (std::abs(m.offset_seconds) <= threshold) {
            filtered.push_back(m);
        }
    }

    // 如果过滤后为空，保留原始数据
    if (filtered.empty()) {
        return;
    }

    // 更新缓冲区
    source.buffer = std::move(filtered);

    // 重新计算统计信息
    UpdateSourceStats(source);
}

// ============================================================================
// 内部方法 - 源评分
// ============================================================================

double SourceManager::CalculateSourceScore(const SourceData& source) const {
    // 1. Stratum 评分：层级越低越好
    double stratum_score = 1.0 / (source.stratum * source.stratum);

    // 2. Delay 评分：延迟越小越好
    double delay_score = 1.0 / (1.0 + source.current_delay);

    // 3. Jitter 评分：抖动越小越好
    double jitter_score = 1.0 / (1.0 + source.current_jitter);

    // 4. Reachability 评分：可达性越高越好
    int reach_count = source.GetReachCount();
    double reachability_score = reach_count / 8.0;

    // 5. RMS Offset 评分：偏差 RMS 越小越好
    double rms_offset_score = 1.0 / (1.0 + source.rms_offset);

    // 综合加权评分
    double score = stratum_score * 0.2 +
                   delay_score * 0.3 +
                   jitter_score * 0.3 +
                   reachability_score * 0.1 +
                   rms_offset_score * 0.1;

    // 应用手动权重（如果设置）
    if (source.config.weight > 0.0) {
        score *= source.config.weight;
    }

    return score;
}

// ============================================================================
// 内部方法 - FalseTicker 检测
// ============================================================================

bool SourceManager::IsFalseTicker(const SourceData& candidate,
                                   const std::vector<SourceData*>& all_sources) const {
    // 如果只有一个源，无法判断
    if (all_sources.size() < 2) {
        return false;
    }

    // 计算其他源的偏差中位数
    std::vector<double> other_offsets;
    for (const auto* source : all_sources) {
        if (source != &candidate) {
            other_offsets.push_back(source->current_offset);
        }
    }

    if (other_offsets.empty()) {
        return false;
    }

    // 计算中位数
    std::sort(other_offsets.begin(), other_offsets.end());
    double median_offset = other_offsets[other_offsets.size() / 2];

    // 计算候选源的偏离度
    double deviation = std::abs(candidate.current_offset - median_offset);

    // 计算其他源的标准差
    double sum = 0.0;
    for (double offset : other_offsets) {
        sum += (offset - median_offset) * (offset - median_offset);
    }
    double stddev = std::sqrt(sum / other_offsets.size());

    // 如果候选源的偏差明显偏离中位数（超过3倍标准差或超过3倍jitter）
    double threshold = std::max(stddev, candidate.current_jitter) * kFalseTickerThreshold;

    return deviation > threshold;
}

// ============================================================================
// 内部方法 - 权重计算
// ============================================================================

double SourceManager::CalculateWeight(const SourceData& source) const {
    // 基础权重 = 评分
    double base_weight = source.score;

    // 距离惩罚：延迟 + 色散 + 抖动
    double distance_penalty = 1.0 / (1.0 + source.current_delay +
                                         source.current_dispersion +
                                         source.current_jitter);

    // 状态权重
    double state_weight = 1.0;
    if (source.state == SourceState::Selection) {
        state_weight = 1.5;
    } else if (source.state == SourceState::Backup) {
        state_weight = 0.5;
    }

    // 总权重
    return base_weight * distance_penalty * state_weight;
}

// ============================================================================
// 内部方法 - 统计信息更新
// ============================================================================

void SourceManager::UpdateSourceStats(SourceData& source) {
    if (source.buffer.empty()) {
        return;
    }

    // 计算偏差 RMS
    double sum_squares = 0.0;
    for (const auto& m : source.buffer) {
        sum_squares += m.offset_seconds * m.offset_seconds;
    }
    source.rms_offset = std::sqrt(sum_squares / source.buffer.size());
}

void SourceManager::UpdateReachability(SourceData& source, bool success) {
    // 左移一位
    source.reachability <<= 1;

    // 设置最新位
    if (success) {
        source.reachability |= 1;
    }

    // 如果失败，更新状态
    if (!success && source.reachability == 0) {
        source.state = SourceState::Unreachable;
    }
}

// ============================================================================
// 内部方法 - Jitter 计算
// ============================================================================

double SourceManager::CalculateJitter(const std::deque<NTPMeasurement>& buffer) const {
    if (buffer.size() < 2) {
        return 0.0;
    }

    // 计算偏差变化
    std::vector<double> offsets;
    offsets.reserve(buffer.size());
    for (const auto& m : buffer) {
        offsets.push_back(m.offset_seconds);
    }

    // 计算偏差的平均值
    double mean = std::accumulate(offsets.begin(), offsets.end(), 0.0) / offsets.size();

    // 计算标准差（RMS）
    double sum_squares = 0.0;
    for (double offset : offsets) {
        double diff = offset - mean;
        sum_squares += diff * diff;
    }

    return std::sqrt(sum_squares / offsets.size());
}

// ============================================================================
// 内部方法 - Dispersion 计算
// ============================================================================

double SourceManager::CalculateDispersion(const std::deque<NTPMeasurement>& buffer) const {
    if (buffer.empty()) {
        return 0.0;
    }

    // 计算色散：样本偏差的范围
    double min_offset = buffer[0].offset_seconds;
    double max_offset = buffer[0].offset_seconds;

    for (const auto& m : buffer) {
        min_offset = std::min(min_offset, m.offset_seconds);
        max_offset = std::max(max_offset, m.offset_seconds);
    }

    return (max_offset - min_offset) / 2.0;
}

} // namespace mdntp