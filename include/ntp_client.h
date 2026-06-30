/**
 * @file ntp_client.h
 * @brief NTPv4 协议通讯模块 - 头文件
 *
 * 实现标准 NTPv4 协议的 UDP 客户端，支持多源时间同步。
 * 时间戳采用 64-bit 格式：32-bit 秒 + 32-bit 分数（2^-32 秒精度）。
 *
 * 时间戳语义（RFC 5905）：
 *   T1 (Originate) : 客户端发送请求时的本地时间
 *   T2 (Receive)   : 服务器收到请求时的服务器时间
 *   T3 (Transmit)  : 服务器发送响应时的服务器时间
 *   T4 (Destination): 客户端收到响应时的本地时间
 *
 *   offset = ((T2 - T1) + (T3 - T4)) / 2
 *   delay  = (T4 - T1) - (T3 - T2)
 */

#ifndef MDNTP_NTP_CLIENT_H
#define MDNTP_NTP_CLIENT_H

#define NOMINMAX
#define _WINSOCKAPI_
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <string>
#include <vector>
#include <chrono>
#include <sstream>

namespace mdntp {

// ============================================================================
// NTPv4 协议常量
// ============================================================================

/// NTP 默认端口
constexpr uint16_t kNtpDefaultPort = 123;

/// NTP 版本号
constexpr uint8_t  kNtpVersion = 4;

/// NTP 模式
enum class NtpMode : uint8_t {
    Reserved          = 0,
    SymmetricActive   = 1,
    SymmetricPassive  = 2,
    Client            = 3,
    Server            = 4,
    Broadcast         = 5,
    NtpControlMessage = 6,
    Private           = 7
};

/// 闰秒指示 (Leap Indicator)
enum class NtpLeapIndicator : uint8_t {
    NoWarning        = 0,
    LastMinute61Sec  = 1,
    LastMinute59Sec  = 2,
    AlarmCondition   = 3
};

/// NTP 分层 (Stratum)
enum class NtpStratum : uint8_t {
    KissOfDeath      = 0,
    Primary          = 1,
    SecondaryStart   = 2,
    SecondaryEnd     = 15,
    ReservedStart    = 16,
    ReservedEnd      = 255
};

/// NTP 报文长度（标准 48 字节，不含认证扩展）
constexpr size_t kNtpPacketSize = 48;

/// NTP 纪元与 Unix 纪元的差值（秒）
/// NTP 从 1900-01-01 00:00:00 UTC 开始，Unix 从 1970-01-01 00:00:00 UTC 开始
constexpr uint64_t kNtpEpochOffsetSeconds = 2208988800ULL;

/// FILETIME 纪元与 Unix 纪元的差值（100 纳秒单位）
/// 1970-01-01 00:00:00 UTC = 116444736000000000 (100ns intervals since 1601-01-01)
constexpr uint64_t kFileTimeEpochOffset = 116444736000000000ULL;

// ============================================================================
// NTP 64-bit 时间戳（32-bit 秒 + 32-bit 分数）
// ============================================================================

/**
 * @brief NTP 短格式时间戳（64-bit）
 *
 * 严格按 RFC 5905 定义：32-bit 秒 + 32-bit 分数部分
 * 分数部分精度为 2^-32 秒 ≈ 232 皮秒
 */
struct NtpTimestamp64 {
    uint32_t seconds;      ///< 秒数（自 NTP 纪元 1900-01-01）
    uint32_t fraction;     ///< 分数部分（2^-32 秒单位）

    /// 默认构造：零值
    NtpTimestamp64() : seconds(0), fraction(0) {}

    /// 从秒和分数构造
    NtpTimestamp64(uint32_t sec, uint32_t frac) : seconds(sec), fraction(frac) {}

    /// 转换为秒（双精度浮点数）
    double ToSeconds() const {
        return static_cast<double>(seconds) +
               static_cast<double>(fraction) / 4294967296.0;
    }

    /// 从秒构造（双精度浮点数）
    static NtpTimestamp64 FromSeconds(double sec);
};

/**
 * @brief NTP 长格式时间戳（128-bit，用于内部高精度计算）
 */
struct NtpTimestamp128 {
    uint64_t seconds;      ///< 秒数
    uint64_t fraction;     ///< 分数部分（2^-64 秒单位）
};

// ============================================================================
// NTP 报文结构（48 字节标准包）
// ============================================================================

#pragma pack(push, 1)
/**
 * @brief NTPv4 报文头结构（48 字节）
 *
 * 字段顺序严格遵循 RFC 5905 第 7.3 节，网络字节序（大端）。
 */
struct NtpPacket {
    // --- 第 0 字 (4 bytes) ---
    uint8_t  li_vn_mode;       ///< [0] LI(2bit) + VN(3bit) + Mode(3bit)
    uint8_t  stratum;          ///< [1] 分层 (stratum)
    uint8_t  poll;             ///< [2] 轮询间隔（2 的幂，秒）
    uint8_t  precision;        ///< [3] 时钟精度（2 的幂，秒）

    // --- 第 1 字 (4 bytes) ---
    uint32_t root_delay;       ///< [4-7] 到主源的总往返延迟（NTP 短格式）

    // --- 第 2 字 (4 bytes) ---
    uint32_t root_dispersion;  ///< [8-11] 总色散（NTP 短格式）

    // --- 第 3 字 (4 bytes) ---
    uint32_t ref_id;           ///< [12-15] 参考时钟标识符

    // --- 第 4-5 字 (8 bytes) ---
    uint32_t ref_ts_sec;       ///< [16-19] 参考时间戳 - 秒
    uint32_t ref_ts_frac;      ///< [20-23] 参考时间戳 - 分数

    // --- 第 6-7 字 (8 bytes) ---
    uint32_t orig_ts_sec;      ///< [24-27] 起始时间戳 - 秒 (T1)
    uint32_t orig_ts_frac;     ///< [28-31] 起始时间戳 - 分数

    // --- 第 8-9 字 (8 bytes) ---
    uint32_t recv_ts_sec;      ///< [32-35] 接收时间戳 - 秒 (T2)
    uint32_t recv_ts_frac;     ///< [36-39] 接收时间戳 - 分数

    // --- 第 10-11 字 (8 bytes) ---
    uint32_t xmit_ts_sec;      ///< [40-43] 发送时间戳 - 秒 (T3)
    uint32_t xmit_ts_frac;     ///< [44-47] 发送时间戳 - 分数

    // (可选的认证扩展字段，本模块暂不实现)

    /// 默认构造：清零
    NtpPacket();

    /// 设置 LI、VN、Mode 字段
    void SetLiVnMode(NtpLeapIndicator li, uint8_t vn, NtpMode mode);

    /// 获取 LI 字段
    NtpLeapIndicator GetLi() const;

    /// 获取 VN 字段
    uint8_t GetVn() const;

    /// 获取 Mode 字段
    NtpMode GetMode() const;
};
#pragma pack(pop)

// 确保报文大小正确
static_assert(sizeof(NtpPacket) == kNtpPacketSize, "NTP packet must be exactly 48 bytes");

// ============================================================================
// 测量结果结构
// ============================================================================

/**
 * @brief NTP 测量结果
 *
 * 所有时间戳统一使用 FILETIME 格式（100 纳秒单位，自 1601-01-01 UTC）
 * 便于与 Windows API 直接交互。
 */
struct NTPMeasurement {
    // 时间戳（FILETIME 格式：100 纳秒，自 1601-01-01 UTC）
    uint64_t t1;   ///< 客户端发送请求时间 (originate)
    uint64_t t2;   ///< 服务器接收请求时间 (receive)
    uint64_t t3;   ///< 服务器发送响应时间 (transmit)
    uint64_t t4;   ///< 客户端接收响应时间 (destination)

    // 计算结果（秒为单位，双精度）
    double offset_seconds;      ///< 时钟偏移 (T2-T1 + T3-T4) / 2
    double delay_seconds;       ///< 往返延迟 (T4-T1) - (T3-T2)
    double dispersion_seconds;  ///< 色散（来自 root_dispersion + 本地估计）

    // 服务器信息
    uint8_t  stratum;          ///< 服务器分层
    uint8_t  poll;             ///< 轮询间隔（2 的幂）
    uint8_t  precision;        ///< 服务器精度（2 的幂）
    uint32_t ref_id;           ///< 参考 ID
    uint8_t  reachability;     ///< 可达性（8 位移位寄存器）

    bool     is_valid;         ///< 测量结果是否有效
    std::string server_addr;   ///< 服务器地址
    uint16_t server_port;      ///< 服务器端口

    /// 默认构造
    NTPMeasurement();

    /// 转换为字符串（调试用）
    std::string ToString() const;
};

// ============================================================================
// 时间戳转换工具
// ============================================================================

class TimeUtil {
public:
    /**
     * @brief 获取当前 QPC 计数器值
     */
    static int64_t GetQpcValue();

    /**
     * @brief 获取 QPC 频率（每秒计数）
     */
    static int64_t GetQpcFrequency();

    /**
     * @brief QPC 计数器值转换为 FILETIME（100 纳秒单位）
     * @param qpc QPC 计数器值
     * @return FILETIME 格式时间（自 1601-01-01 UTC）
     */
    static uint64_t QpcToFileTime(int64_t qpc);

    /**
     * @brief FILETIME 转换为 Unix 时间戳（微秒）
     * @param filetime FILETIME 格式时间
     * @return Unix 时间戳（微秒，自 1970-01-01 UTC）
     */
    static int64_t FileTimeToUnixUsec(uint64_t filetime);

    /**
     * @brief Unix 时间戳（微秒）转换为 FILETIME
     */
    static uint64_t UnixUsecToFileTime(int64_t unix_usec);

    /**
     * @brief NTP 时间戳转换为 FILETIME
     * @param ntp_sec NTP 秒数
     * @param ntp_frac NTP 分数部分
     * @return FILETIME 格式时间
     */
    static uint64_t NtpToFileTime(uint32_t ntp_sec, uint32_t ntp_frac);

    /**
     * @brief FILETIME 转换为 NTP 时间戳
     * @param filetime FILETIME 格式时间
     * @param[out] ntp_sec NTP 秒数
     * @param[out] ntp_frac NTP 分数部分
     */
    static void FileTimeToNtp(uint64_t filetime, uint32_t& ntp_sec, uint32_t& ntp_frac);

    /**
     * @brief 获取当前系统时间的 FILETIME
     */
    static uint64_t GetSystemTimeAsFileTime();

    /**
     * @brief 睡眠指定微秒数（精确等待）
     * @param usec 微秒数
     */
    static void SleepUsec(uint32_t usec);

    /**
     * @brief 初始化时间工具（自动调用，也可手动调用）
     */
    static void Initialize();

    /**
     * @brief 重新初始化时间工具（在系统时间调整后调用）
     * 用于重新校准 QPC → FILETIME 基准，确保 QpcToFileTime 正确工作
     */
    static void Reinitialize();

    /**
     * @brief 快速重新校准 QPC → FILETIME 基准
     * 用于 Slew 调整期间，每次 NTP 查询前调用以确保基准准确
     * 比 Reinitialize() 更轻量，只做一次采样
     */
    static void Recalibrate();

private:
    static int64_t qpc_frequency_;
    static int64_t qpc_base_;
    static uint64_t filetime_base_;
    static bool initialized_;
};

// ============================================================================
// NTP 客户端类
// ============================================================================

/**
 * @brief NTP 客户端类
 *
 * 实现标准 NTPv4 客户端协议，通过 UDP 与 NTP 服务器通信。
 * 使用 QueryPerformanceCounter 精确记录 T1/T4 时间戳。
 */
class NTPClient {
public:
    /// 错误码
    enum class Error {
        Success = 0,
        NotInitialized,
        WinsockInitFailed,
        SocketCreateFailed,
        BindFailed,
        SetSockOptFailed,
        IoCtlFailed,
        DnsResolveFailed,
        SendFailed,
        ReceiveTimeout,
        ReceiveFailed,
        InvalidPacket,
        InvalidResponse,
        ServerKissOfDeath,
        BufferTooSmall,
        InvalidParameter,
        UnknownError
    };

    /**
     * @brief 构造函数
     */
    NTPClient();

    /**
     * @brief 析构函数
     */
    ~NTPClient();

    /**
     * @brief 初始化 NTP 客户端（初始化 Winsock）
     * @return 错误码
     */
    Error Initialize();

    /**
     * @brief 清理资源
     */
    void Cleanup();

    /**
     * @brief 向 NTP 服务器发送请求并获取测量结果
     *
     * @param server    服务器地址（域名或 IP）
     * @param port      服务器端口
     * @param timeout_ms 接收超时（毫秒）
     * @param max_retries 最大重试次数
     * @param[out] measurement 测量结果
     * @return 错误码
     */
    Error Query(const std::string& server,
                uint16_t port,
                uint32_t timeout_ms,
                uint32_t max_retries,
                NTPMeasurement& measurement);

    /**
     * @brief 获取最后一次错误描述
     */
    std::string GetLastErrorString() const { return last_error_str_; }

    /**
     * @brief 错误码转字符串
     */
    static std::string ErrorToString(Error err);

private:
    /**
     * @brief 创建 UDP socket
     */
    Error CreateSocket();

    /**
     * @brief 关闭 socket
     */
    void CloseSocket();

    /**
     * @brief 解析主机名
     */
    Error ResolveHost(const std::string& server, uint16_t port, sockaddr_in& addr);

    /**
     * @brief 构建 NTP 请求包
     */
    void BuildRequestPacket(NtpPacket& packet);

    /**
     * @brief 发送 NTP 请求并接收响应
     */
    Error SendReceive(const sockaddr_in& server_addr,
                      uint32_t timeout_ms,
                      NtpPacket& response,
                      int64_t& qpc_t1,
                      int64_t& qpc_t4);

    /**
     * @brief 解析 NTP 响应，计算测量结果
     */
    Error ParseResponse(const NtpPacket& response,
                        const std::string& server,
                        uint16_t port,
                        int64_t qpc_t1,
                        int64_t qpc_t4,
                        NTPMeasurement& measurement);

    /**
     * @brief 验证 NTP 响应包是否有效
     */
    bool ValidateResponse(const NtpPacket& response);

    // 成员变量
    bool     initialized_;
    SOCKET   socket_;
    std::string last_error_str_;
};

struct ParallelQueryResult {
    std::string server;
    NTPMeasurement measurement;
    bool success;
    NTPClient::Error error;
};

} // namespace mdntp

#endif // MDNTP_NTP_CLIENT_H
