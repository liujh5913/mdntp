/**
 * @file ntp_client.cpp
 * @brief NTPv4 协议通讯模块 - 实现文件
 *
 * 实现标准 NTPv4 协议的 UDP 客户端。
 */

#include "ntp_client.h"

#include <cstring>
#include <cstdio>
#include <sstream>
#include <iomanip>
#include <cmath>

#pragma comment(lib, "Ws2_32.lib")

namespace mdntp {

// ============================================================================
// NtpTimestamp64 静态方法
// ============================================================================

NtpTimestamp64 NtpTimestamp64::FromSeconds(double sec) {
    NtpTimestamp64 ts;
    double int_part;
    double frac_part = std::modf(sec, &int_part);
    ts.seconds = static_cast<uint32_t>(int_part);
    ts.fraction = static_cast<uint32_t>(frac_part * 4294967296.0);
    return ts;
}

// ============================================================================
// NtpPacket 方法
// ============================================================================

NtpPacket::NtpPacket() {
    memset(this, 0, sizeof(NtpPacket));
}

void NtpPacket::SetLiVnMode(NtpLeapIndicator li, uint8_t vn, NtpMode mode) {
    uint8_t li_val = static_cast<uint8_t>(li) & 0x03;
    uint8_t vn_val = vn & 0x07;
    uint8_t mode_val = static_cast<uint8_t>(mode) & 0x07;
    li_vn_mode = static_cast<uint8_t>((li_val << 6) | (vn_val << 3) | mode_val);
}

NtpLeapIndicator NtpPacket::GetLi() const {
    return static_cast<NtpLeapIndicator>((li_vn_mode >> 6) & 0x03);
}

uint8_t NtpPacket::GetVn() const {
    return static_cast<uint8_t>((li_vn_mode >> 3) & 0x07);
}

NtpMode NtpPacket::GetMode() const {
    return static_cast<NtpMode>(li_vn_mode & 0x07);
}

// ============================================================================
// NTPMeasurement 方法
// ============================================================================

NTPMeasurement::NTPMeasurement()
    : t1(0)
    , t2(0)
    , t3(0)
    , t4(0)
    , offset_seconds(0.0)
    , delay_seconds(0.0)
    , dispersion_seconds(0.0)
    , stratum(0)
    , poll(0)
    , precision(0)
    , ref_id(0)
    , reachability(0)
    , is_valid(false)
    , server_port(0) {}

std::string NTPMeasurement::ToString() const {
    std::ostringstream oss;
    oss << "NTPMeasurement {" << std::endl;
    oss << "  server: " << server_addr << ":" << server_port << std::endl;
    oss << "  valid: " << (is_valid ? "true" : "false") << std::endl;
    oss << "  stratum: " << static_cast<int>(stratum) << std::endl;
    oss << "  offset: " << std::fixed << std::setprecision(9) << offset_seconds << " s" << std::endl;
    oss << "  delay: " << std::fixed << std::setprecision(9) << delay_seconds << " s" << std::endl;
    oss << "  dispersion: " << std::fixed << std::setprecision(9) << dispersion_seconds << " s" << std::endl;
    oss << "  t1 (FILETIME): " << t1 << std::endl;
    oss << "  t2 (FILETIME): " << t2 << std::endl;
    oss << "  t3 (FILETIME): " << t3 << std::endl;
    oss << "  t4 (FILETIME): " << t4 << std::endl;
    oss << "  reachability: 0x" << std::hex << static_cast<int>(reachability) << std::dec << std::endl;
    oss << "}";
    return oss.str();
}

// ============================================================================
// TimeUtil 静态成员初始化
// ============================================================================

int64_t  TimeUtil::qpc_frequency_ = 0;
int64_t  TimeUtil::qpc_base_ = 0;
uint64_t TimeUtil::filetime_base_ = 0;
bool     TimeUtil::initialized_ = false;

// ============================================================================
// TimeUtil 私有初始化
// ============================================================================

void TimeUtil::Initialize() {
    if (initialized_) {
        return;
    }

    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    qpc_frequency_ = freq.QuadPart;

    // 同时获取 QPC 和系统时间，建立基准对应关系
    // 多次采样，选择 QPC 增量与预期最接近的样本（减少调度延迟影响）
    const int kSamples = 11;
    struct Sample { int64_t qpc_before; uint64_t ft; int64_t qpc_after; };
    Sample samples[kSamples];

    for (int i = 0; i < kSamples; ++i) {
        LARGE_INTEGER qpc1, qpc2;
        FILETIME ft;

        // 夹取法：记录系统时间前后的 QPC 值
        QueryPerformanceCounter(&qpc1);
        GetSystemTimePreciseAsFileTime(&ft);
        QueryPerformanceCounter(&qpc2);

        ULARGE_INTEGER uli;
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;

        samples[i].qpc_before = qpc1.QuadPart;
        samples[i].ft = uli.QuadPart;
        samples[i].qpc_after = qpc2.QuadPart;

        Sleep(1);
    }

    // 选择延迟最小的样本（qpc_after - qpc_before 最小）
    int best_idx = 0;
    int64_t best_latency = samples[0].qpc_after - samples[0].qpc_before;
    for (int i = 1; i < kSamples; ++i) {
        int64_t latency = samples[i].qpc_after - samples[i].qpc_before;
        if (latency < best_latency) {
            best_latency = latency;
            best_idx = i;
        }
    }

    // 用最佳样本的 QPC 中间值作为基准
    qpc_base_ = (samples[best_idx].qpc_before + samples[best_idx].qpc_after) / 2;
    filetime_base_ = samples[best_idx].ft;

    initialized_ = true;
}

void TimeUtil::Reinitialize() {
    // 强制重新校准 QPC → FILETIME 基准
    // 用于 SetSystemTime 调整后，确保 QpcToFileTime 计算正确
    initialized_ = false;
    Initialize();
}

void TimeUtil::Recalibrate() {
    // 快速重新校准 QPC → FILETIME 基准
    // 用于 Slew 调整期间，每次 NTP 查询前调用
    // 只做一次快速采样，比 Initialize() 轻量很多
    if (!initialized_) {
        Initialize();
        return;
    }

    LARGE_INTEGER qpc1, qpc2;
    FILETIME ft;

    // 夹取法：一次采样
    QueryPerformanceCounter(&qpc1);
    GetSystemTimePreciseAsFileTime(&ft);
    QueryPerformanceCounter(&qpc2);

    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;

    // 用 QPC 中间值作为基准
    qpc_base_ = (qpc1.QuadPart + qpc2.QuadPart) / 2;
    filetime_base_ = uli.QuadPart;
}

// ============================================================================
// TimeUtil 公共方法
// ============================================================================

int64_t TimeUtil::GetQpcValue() {
    Initialize();
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    return qpc.QuadPart;
}

int64_t TimeUtil::GetQpcFrequency() {
    Initialize();
    return qpc_frequency_;
}

uint64_t TimeUtil::QpcToFileTime(int64_t qpc) {
    Initialize();

    // 计算 QPC 差值（相对基准）
    int64_t qpc_delta = qpc - qpc_base_;

    // 转换为 100 纳秒单位
    // 公式: filetime = filetime_base_ + (qpc_delta * 10000000) / qpc_frequency_
    // 使用 128-bit 精度避免溢出
    LARGE_INTEGER qpc_delta_li;
    qpc_delta_li.QuadPart = qpc_delta;

    // 使用 64-bit 乘法（qpc_delta * 10000000 / qpc_frequency_
    // qpc_delta 和 qpc_frequency_ 都是 int64_t
    // 使用 __int128 在 MSVC 不支持，改用高/低 32 位分解或者直接用 MulDiv64 思路
    // 这里用 long double 保证精度（100ns 单位，double 有 ~15 位有效数字，足够）
    long double delta_100ns = static_cast<long double>(qpc_delta) * 10000000.0L /
                            static_cast<long double>(qpc_frequency_);

    int64_t delta_int = static_cast<int64_t>(delta_100ns);
    uint64_t result = static_cast<uint64_t>(static_cast<int64_t>(filetime_base_) + delta_int);

    return result;
}

int64_t TimeUtil::FileTimeToUnixUsec(uint64_t filetime) {
    // FILETIME 是 100 纳秒单位，自 1601-01-01
    // Unix 微秒，自 1970-01-01
    // 差值: 11644473600 秒 = 11644473600000000 微秒 = 116444736000000000 (100ns)
    if (filetime <= kFileTimeEpochOffset) {
        return 0;
    }
    uint64_t unix_100ns = filetime - kFileTimeEpochOffset;
    return static_cast<int64_t>(unix_100ns / 10); // 100ns -> us
}

uint64_t TimeUtil::UnixUsecToFileTime(int64_t unix_usec) {
    uint64_t unix_100ns = static_cast<uint64_t>(unix_usec) * 10ULL;
    return unix_100ns + kFileTimeEpochOffset;
}

uint64_t TimeUtil::NtpToFileTime(uint32_t ntp_sec, uint32_t ntp_frac) {
    // NTP 时间 -> 秒 + 分数(2^-32)
    // NTP 纪元: 1900-01-01 00:00:00 UTC
    // Unix 纪元: 1970-01-01 00:00:00 UTC
    // 差值: 2208988800 秒

    // 转换到 Unix 秒
    uint64_t unix_sec = static_cast<uint64_t>(ntp_sec) - kNtpEpochOffsetSeconds;

    // 转换分数部分到 100 纳秒
    // ntp_frac / 2^32 秒 = ntp_frac * 10^7 / 2^32 (100ns)
    // 即: ntp_frac * 10000000 / 4294967296
    uint64_t frac_100ns = (static_cast<uint64_t>(ntp_frac) * 10000000ULL) >> 32;

    // 总 100 纳秒（Unix 纪元起）
    uint64_t unix_100ns = unix_sec * 10000000ULL + frac_100ns;

    // 转换到 FILETIME 纪元（1601-01-01）
    return unix_100ns + kFileTimeEpochOffset;
}

void TimeUtil::FileTimeToNtp(uint64_t filetime, uint32_t& ntp_sec, uint32_t& ntp_frac) {
    // FILETIME -> Unix 100ns
    uint64_t unix_100ns = filetime - kFileTimeEpochOffset;

    // Unix 秒和分数
    uint64_t unix_sec = unix_100ns / 10000000ULL;
    uint64_t unix_frac_100ns = unix_100ns % 10000000ULL;

    // Unix -> NTP 秒
    ntp_sec = static_cast<uint32_t>(unix_sec + kNtpEpochOffsetSeconds);

    // 分数部分: unix_frac_100ns / 10^7 秒 = NTP fraction / 2^32
    // fraction = unix_frac_100ns * 2^32 / 10^7
    ntp_frac = static_cast<uint32_t>((unix_frac_100ns << 32) / 10000000ULL);
}

uint64_t TimeUtil::GetSystemTimeAsFileTime() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    return uli.QuadPart;
}

void TimeUtil::SleepUsec(uint32_t usec) {
    if (usec == 0) {
        return;
    }

    // 对于较小的延时，使用 QPC 忙等待以保证精度
    if (usec < 1000) {
        int64_t freq = GetQpcFrequency();
        int64_t start = GetQpcValue();
        int64_t wait_ticks = static_cast<int64_t>(static_cast<double>(usec) * freq / 1000000.0);
        while (GetQpcValue() - start < wait_ticks) {
            // 忙等待
            YieldProcessor();
        }
        return;
    }

    // 较大的延时使用 Sleep（毫秒精度）
    DWORD ms = usec / 1000;
    Sleep(ms);

    // 剩余微秒部分用忙等待
    uint32_t remaining_usec = usec % 1000;
    if (remaining_usec > 0) {
        int64_t freq = GetQpcFrequency();
        int64_t start = GetQpcValue();
        int64_t wait_ticks = static_cast<int64_t>(static_cast<double>(remaining_usec) * freq / 1000000.0);
        while (GetQpcValue() - start < wait_ticks) {
            YieldProcessor();
        }
    }
}

// ============================================================================
// NTPClient 构造/析构
// ============================================================================

NTPClient::NTPClient()
    : initialized_(false)
    , socket_(INVALID_SOCKET) {}

NTPClient::~NTPClient() {
    Cleanup();
}

// ============================================================================
// NTPClient 初始化/清理
// ============================================================================

NTPClient::Error NTPClient::Initialize() {
    if (initialized_) {
        return Error::Success;
    }

    // 初始化 Winsock
    WSADATA wsaData;
    int result = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (result != 0) {
        last_error_str_ = "WSAStartup failed: " + std::to_string(result);
        return Error::WinsockInitFailed;
    }

    // 确认版本
    if (LOBYTE(wsaData.wVersion) != 2 || HIBYTE(wsaData.wVersion) != 2) {
        WSACleanup();
        last_error_str_ = "Winsock version 2.2 not available";
        return Error::WinsockInitFailed;
    }

    // 确保 TimeUtil 已初始化
    TimeUtil::Initialize();

    initialized_ = true;
    return Error::Success;
}

void NTPClient::Cleanup() {
    CloseSocket();

    if (initialized_) {
        WSACleanup();
        initialized_ = false;
    }
}

// ============================================================================
// NTPClient Socket 管理
// ============================================================================

NTPClient::Error NTPClient::CreateSocket() {
    if (!initialized_) {
        return Error::NotInitialized;
    }

    if (socket_ != INVALID_SOCKET) {
        return Error::Success;
    }

    // 创建 UDP socket
    socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_ == INVALID_SOCKET) {
        last_error_str_ = "socket() failed: " + std::to_string(WSAGetLastError());
        return Error::SocketCreateFailed;
    }

    // 设置为非阻塞模式
    u_long mode = 1;
    if (ioctlsocket(socket_, FIONBIO, &mode) != 0) {
        last_error_str_ = "ioctlsocket(FIONBIO) failed: " + std::to_string(WSAGetLastError());
        CloseSocket();
        return Error::IoCtlFailed;
    }

    // 设置接收缓冲区大小（64KB 足够）
    int recv_buf = 65536;
    if (setsockopt(socket_, SOL_SOCKET, SO_RCVBUF,
                   reinterpret_cast<const char*>(&recv_buf), sizeof(recv_buf)) != 0) {
        // 非致命错误，继续
    }

    return Error::Success;
}

void NTPClient::CloseSocket() {
    if (socket_ != INVALID_SOCKET) {
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
    }
}

// ============================================================================
// NTPClient DNS 解析
// ============================================================================

NTPClient::Error NTPClient::ResolveHost(const std::string& server,
                                        uint16_t port,
                                        sockaddr_in& addr)
{
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    // 先尝试直接解析为 IPv4 地址
    if (InetPtonA(AF_INET, server.c_str(), &addr.sin_addr) == 1) {
        return Error::Success;
    }

    // 否则用 DNS 解析
    addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    addrinfo* result = nullptr;
    int ret = getaddrinfo(server.c_str(), nullptr, &hints, &result);
    if (ret != 0 || result == nullptr) {
        last_error_str_ = "getaddrinfo() failed for " + server + ": " + std::to_string(ret);
        return Error::DnsResolveFailed;
    }

    // 取第一个结果
    sockaddr_in* sin = reinterpret_cast<sockaddr_in*>(result->ai_addr);
    addr.sin_addr = sin->sin_addr;

    freeaddrinfo(result);
    return Error::Success;
}

// ============================================================================
// NTPClient 请求包构建
// ============================================================================

void NTPClient::BuildRequestPacket(NtpPacket& packet) {
    memset(&packet, 0, sizeof(packet));

    // 设置 LI=0 (no warning), VN=4, Mode=3 (client)
    packet.SetLiVnMode(NtpLeapIndicator::NoWarning, kNtpVersion, NtpMode::Client);

    // stratum = 0 (unspecified)
    packet.stratum = 0;

    // poll = 4 (16 秒) - 客户端建议值
    packet.poll = 4;

    // precision = -6 (约 15 微秒精度) - 2^-6 = 0.015625 秒
    // 实际 Windows 系统精度通常更高，这里给个保守值
    packet.precision = static_cast<uint8_t>(-6 & 0xFF);

    // root delay / dispersion 都为 0
    packet.root_delay = 0;
    packet.root_dispersion = 0;

    // ref_id = 0
    packet.ref_id = 0;

    // 所有时间戳初始化为 0
    // 注意： transmit timestamp 会在发送前由发送前用当前时间填充
    // 但为了安全，我们不填 transmit 时间戳用当前时间
    uint64_t now_ft = TimeUtil::GetSystemTimeAsFileTime();
    uint32_t ntp_sec, ntp_frac;
    TimeUtil::FileTimeToNtp(now_ft, ntp_sec, ntp_frac);

    packet.xmit_ts_sec = htonl(ntp_sec);
    packet.xmit_ts_frac = htonl(ntp_frac);
}

// ============================================================================
// NTPClient 发送/接收
// ============================================================================

NTPClient::Error NTPClient::SendReceive(const sockaddr_in& server_addr,
                                        uint32_t timeout_ms,
                                        NtpPacket& response,
                                        int64_t& qpc_t1,
                                        int64_t& qpc_t4)
{
    // 构建请求包
    NtpPacket request;
    BuildRequestPacket(request);

    // 发送前立即记录 QPC 时间（T1）
    qpc_t1 = TimeUtil::GetQpcValue();

    // 发送请求
    int sent = sendto(socket_,
                       reinterpret_cast<const char*>(&request),
                       sizeof(request),
                       0,
                       reinterpret_cast<const sockaddr*>(&server_addr),
                       sizeof(server_addr));

    if (sent == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) {
            // 非阻塞模式下发送缓冲区满，等一下再试
            fd_set writefds;
            FD_ZERO(&writefds);
            FD_SET(socket_, &writefds);
            timeval tv;
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            int sel = select(0, nullptr, &writefds, nullptr, &tv);
            if (sel <= 0) {
                last_error_str_ = "send select timeout or error";
                return Error::SendFailed;
            }
            sent = sendto(socket_,
                          reinterpret_cast<const char*>(&request),
                          sizeof(request),
                          0,
                          reinterpret_cast<const sockaddr*>(&server_addr),
                          sizeof(server_addr));
            if (sent == SOCKET_ERROR) {
                last_error_str_ = "sendto() failed: " + std::to_string(WSAGetLastError());
                return Error::SendFailed;
            }
        } else {
            last_error_str_ = "sendto() failed: " + std::to_string(err);
            return Error::SendFailed;
        }
    }

    if (sent != sizeof(request)) {
        last_error_str_ = "sendto() sent incomplete packet: " + std::to_string(sent);
        return Error::SendFailed;
    }

    // 使用 select 等待响应
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(socket_, &readfds);

    timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int sel = select(0, &readfds, nullptr, nullptr, &tv);

    if (sel == 0) {
        last_error_str_ = "receive timeout after " + std::to_string(timeout_ms) + " ms";
        return Error::ReceiveTimeout;
    }

    if (sel == SOCKET_ERROR) {
        last_error_str_ = "select() failed: " + std::to_string(WSAGetLastError());
        return Error::ReceiveFailed;
    }

    // 接收响应
    sockaddr_in from_addr;
    int from_len = sizeof(from_addr);
    memset(&response, 0, sizeof(response));

    int received = recvfrom(socket_,
                          reinterpret_cast<char*>(&response),
                          sizeof(response),
                          0,
                          reinterpret_cast<sockaddr*>(&from_addr),
                          &from_len);

    // 接收完成后立即记录 QPC 时间（T4）
    qpc_t4 = TimeUtil::GetQpcValue();

    if (received == SOCKET_ERROR) {
        last_error_str_ = "recvfrom() failed: " + std::to_string(WSAGetLastError());
        return Error::ReceiveFailed;
    }

    if (received < static_cast<int>(kNtpPacketSize)) {
        last_error_str_ = "received packet too small: " + std::to_string(received) + " bytes";
        return Error::InvalidPacket;
    }

    // 验证来源（可选，严格模式下可启用）
    // 这里我们允许来自不同端口的响应（某些服务器可能使用随机源端口）

    return Error::Success;
}

// ============================================================================
// NTPClient 响应解析
// ============================================================================

bool NTPClient::ValidateResponse(const NtpPacket& response) {
    // 检查模式必须是 Server (4) 或 SymmetricPassive (2)
    NtpMode mode = response.GetMode();
    if (mode != NtpMode::Server && mode != NtpMode::SymmetricPassive) {
        last_error_str_ = "invalid mode in response: " +
                          std::to_string(static_cast<int>(mode));
        return false;
    }

    // 检查版本号（允许 v3 或 v4）
    uint8_t vn = response.GetVn();
    if (vn < 3 || vn > 4) {
        last_error_str_ = "unsupported NTP version: " + std::to_string(vn);
        return false;
    }

    // 检查 stratum
    uint8_t stratum = response.stratum;
    if (stratum == 0) {
        // Kiss of Death
        last_error_str_ = "server sent Kiss of Death (stratum=0)";
        return false;
    }
    if (stratum > 15) {
        last_error_str_ = "invalid stratum: " + std::to_string(stratum);
        return false;
    }

    // 检查 transmit timestamp 是否非零
    uint32_t xmit_sec = ntohl(response.xmit_ts_sec);
    if (xmit_sec == 0) {
        last_error_str_ = "transmit timestamp is zero";
        return false;
    }

    return true;
}

NTPClient::Error NTPClient::ParseResponse(const NtpPacket& response,
                                          const std::string& server,
                                          uint16_t port,
                                          int64_t qpc_t1,
                                          int64_t qpc_t4,
                                          NTPMeasurement& measurement)
{
    // 先验证响应
    if (!ValidateResponse(response)) {
        return Error::InvalidResponse;
    }

    // 转换 QPC 时间戳到 FILETIME（用于 T1 和 T4，必须来自同一时钟源）
    uint64_t t1_ft = TimeUtil::QpcToFileTime(qpc_t1);
    uint64_t t4_ft = TimeUtil::QpcToFileTime(qpc_t4);

    // 解析 NTP 时间戳（网络字节序 -> 主机字节序）
    uint32_t orig_sec = ntohl(response.orig_ts_sec);
    uint32_t orig_frac = ntohl(response.orig_ts_frac);
    uint32_t recv_sec = ntohl(response.recv_ts_sec);
    uint32_t recv_frac = ntohl(response.recv_ts_frac);
    uint32_t xmit_sec = ntohl(response.xmit_ts_sec);
    uint32_t xmit_frac = ntohl(response.xmit_ts_frac);

    // 转换 NTP 时间戳到 FILETIME
    uint64_t t2_ft = TimeUtil::NtpToFileTime(recv_sec, recv_frac);
    uint64_t t3_ft = TimeUtil::NtpToFileTime(xmit_sec, xmit_frac);

    // 填充测量结果
    measurement.t1 = t1_ft;
    measurement.t2 = t2_ft;
    measurement.t3 = t3_ft;
    measurement.t4 = t4_ft;
    measurement.server_addr = server;
    measurement.server_port = port;

    // 计算 offset 和 delay（秒为单位）
    // offset = ((T2 - T1) + (T3 - T4)) / 2
    // delay = (T4 - T1) - (T3 - T2)
    // FILETIME 单位是 100 纳秒，除以 10^7 得到秒
    double t1_s = static_cast<double>(static_cast<int64_t>(t1_ft)) / 10000000.0;
    double t2_s = static_cast<double>(static_cast<int64_t>(t2_ft)) / 10000000.0;
    double t3_s = static_cast<double>(static_cast<int64_t>(t3_ft)) / 10000000.0;
    double t4_s = static_cast<double>(static_cast<int64_t>(t4_ft)) / 10000000.0;

    measurement.offset_seconds = ((t2_s - t1_s) + (t3_s - t4_s)) / 2.0;
    measurement.delay_seconds = (t4_s - t1_s) - (t3_s - t2_s);

    // 服务器信息
    measurement.stratum = response.stratum;
    measurement.poll = response.poll;
    measurement.precision = response.precision;
    measurement.ref_id = ntohl(response.ref_id);

    // 计算色散
    // root_dispersion (NTP 短格式) + 本地估计色散
    uint32_t root_disp = ntohl(response.root_dispersion);
    // NTP 短格式: 16-bit 秒 + 16-bit 分数
    double root_disp_s = static_cast<double>(root_disp >> 16) +
                        static_cast<double>(root_disp & 0xFFFF) / 65536.0;
    // 加上本地时钟精度估计（~1 毫秒，保守估计）
    measurement.dispersion_seconds = root_disp_s + 0.001;

    // 可达性（首次成功设为 0xff 表示完全可达）
    measurement.reachability = 0xFF;

    // 有效性检查
    if (measurement.delay_seconds < 0) {
        // 负延迟是不可能的，说明数据有问题
        measurement.is_valid = false;
        last_error_str_ = "negative delay: " + std::to_string(measurement.delay_seconds);
        return Error::InvalidResponse;
    }

    // 检查延迟是否合理（大于 1 秒可能有问题，但不是完全无效）
    // 这里允许较大的容忍度，只标记极端情况
    if (measurement.delay_seconds > 60.0) {
        measurement.is_valid = false;
        last_error_str_ = "delay too large: " + std::to_string(measurement.delay_seconds) + "s";
        return Error::InvalidResponse;
    }

    measurement.is_valid = true;
    return Error::Success;
}

// ============================================================================
// NTPClient 主查询接口
// ============================================================================

NTPClient::Error NTPClient::Query(const std::string& server,
                                  uint16_t port,
                                  uint32_t timeout_ms,
                                  uint32_t max_retries,
                                  NTPMeasurement& measurement)
{
    if (!initialized_) {
        return Error::NotInitialized;
    }

    if (server.empty() || port == 0) {
        last_error_str_ = "invalid parameters";
        return Error::InvalidParameter;
    }

    // 每次查询前重新校准 QPC → FILETIME 基准
    // 因为 Slew 调整期间系统时间在逐渐变化，基准需要更新
    TimeUtil::Recalibrate();

    // 解析服务器地址
    sockaddr_in server_addr;
    Error err = ResolveHost(server, port, server_addr);
    if (err != Error::Success) {
        return err;
    }

    // 确保 socket 已创建
    err = CreateSocket();
    if (err != Error::Success) {
        return err;
    }

    // 重试循环
    uint32_t retries = 0;
    while (true) {
        NtpPacket response;
        int64_t qpc_t1 = 0;
        int64_t qpc_t4 = 0;

        Error send_err = SendReceive(server_addr, timeout_ms, response, qpc_t1, qpc_t4);

        if (send_err == Error::Success) {
            // 解析响应
            Error parse_err = ParseResponse(response, server, port, qpc_t1, qpc_t4, measurement);
            if (parse_err == Error::Success) {
                return Error::Success;
            }

            // 解析失败，可能重试
            if (retries >= max_retries) {
                return parse_err;
            }
        } else if (send_err == Error::ReceiveTimeout) {
            // 超时，重试
            if (retries >= max_retries) {
                return send_err;
            }
        } else {
            // 其他错误，直接返回
            return send_err;
        }

        retries++;

        // 重试前短暂等待（指数退避：100ms, 200ms, 400ms...）
        uint32_t wait_ms = 100 * (1u << (retries - 1));
        if (wait_ms > 2000) wait_ms = 2000;
        Sleep(wait_ms);
    }
}

// ============================================================================
// 错误码转字符串
// ============================================================================

std::string NTPClient::ErrorToString(Error err) {
    switch (err) {
        case Error::Success:           return "Success";
        case Error::NotInitialized:    return "Not initialized";
        case Error::WinsockInitFailed: return "Winsock initialization failed";
        case Error::SocketCreateFailed: return "Socket creation failed";
        case Error::BindFailed:      return "Bind failed";
        case Error::SetSockOptFailed: return "setsockopt failed";
        case Error::IoCtlFailed:       return "ioctlsocket failed";
        case Error::DnsResolveFailed:  return "DNS resolution failed";
        case Error::SendFailed:      return "Send failed";
        case Error::ReceiveTimeout:  return "Receive timeout";
        case Error::ReceiveFailed:   return "Receive failed";
        case Error::InvalidPacket:   return "Invalid packet";
        case Error::InvalidResponse: return "Invalid response";
        case Error::ServerKissOfDeath: return "Server Kiss of Death";
        case Error::BufferTooSmall:  return "Buffer too small";
        case Error::InvalidParameter: return "Invalid parameter";
        case Error::UnknownError:    return "Unknown error";
        default:                    return "Unknown error";
    }
}

} // namespace mdntp
