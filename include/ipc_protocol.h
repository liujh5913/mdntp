/**
 * @file ipc_protocol.h
 * @brief MDNTP 服务↔CLI 通信协议（命名管道 + JSON）
 */

#ifndef MDNTP_IPC_PROTOCOL_H
#define MDNTP_IPC_PROTOCOL_H

#include <string>
#include <map>
#include <vector>
#include <cstdint>

namespace mdntp {

// ============================================================================
// 常量定义
// ============================================================================

constexpr const char* kPipeName = "\\\\.\\pipe\\mdntp_service";
constexpr int kBufferSize = 65536;
constexpr int kPipeTimeoutMs = 5000;

// ============================================================================
// 命令类型
// ============================================================================

enum class IpcCommand {
    Unknown,
    Status,
    Sources,
    Adjust,
    Version,
    Stop,
    Config,
    LogLevel
};

// ============================================================================
// 源状态信息
// ============================================================================

struct SourceInfo {
    std::string hostname;
    std::string status;
    uint8_t stratum;
    double offset_ms;
    double prev_offset_ms;
    double delay_ms;
    double jitter_ms;
    double root_distance_ms;
    double score;
    uint8_t reach;
    int poll_interval;
    int64_t last_rx_seconds;

    std::string ToJson() const;
};

// ============================================================================
// 时钟状态信息
// ============================================================================

struct ClockStatusInfo {
    bool is_synced;
    double offset_ms;
    double frequency_ppm;
    std::string primary_source;
    uint64_t uptime_seconds;
    int64_t sync_count;

    std::string ToJson() const;
};

// ============================================================================
// IPC 请求
// ============================================================================

struct IpcRequest {
    IpcCommand command;
    std::map<std::string, std::string> parameters;

    std::string ToJson() const;
    static IpcRequest FromJson(const std::string& json_str);
};

// ============================================================================
// IPC 响应
// ============================================================================

struct IpcResponse {
    bool success;
    std::string error_message;
    std::string data;

    std::string ToJson() const;
    static IpcResponse FromJson(const std::string& json_str);
};

// ============================================================================
// 命名管道客户端
// ============================================================================

class IpcClient {
public:
    IpcClient();
    ~IpcClient();

    bool Connect();
    void Disconnect();

    IpcResponse SendRequest(const IpcRequest& request);

private:
    void* pipe_handle_;
};

// ============================================================================
// JSON 工具函数
// ============================================================================

std::string JsonEscape(const std::string& str);
std::string JsonUnescape(const std::string& str);

} // namespace mdntp

#endif // MDNTP_IPC_PROTOCOL_H