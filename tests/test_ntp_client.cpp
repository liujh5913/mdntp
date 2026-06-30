/**
 * @file test_ntp_client.cpp
 * @brief NTP 客户端单元测试
 *
 * 测试 NTP 协议通讯模块的各项功能：
 * - 时间戳转换
 * - NTP 报文结构
 * - NTPClient 基本功能
 * - 实际 NTP 服务器查询（可选，需网络）
 */

#include "ntp_client.h"

#include <iostream>
#include <iomanip>
#include <string>
#include <vector>
#include <cmath>
#include <sstream>

using namespace mdntp;

// ============================================================================
// 测试框架（简易版）
// ============================================================================

struct TestResult {
    std::string test_name;   // 改名避免与宏参数冲突
    bool passed;
    std::string message;
};

static std::vector<TestResult> g_results;
static int g_passed = 0;
static int g_failed = 0;

#define TEST_ASSERT(cond, msg) \
    do { \
        if (!(cond)) { \
            result.passed = false; \
            result.message = msg; \
            return; \
        } \
    } while (0)

#define TEST_ASSERT_NEAR(val, expected, eps, msg) \
    do { \
        if (std::abs((val) - (expected)) > (eps)) { \
            result.passed = false; \
            std::ostringstream oss; \
            oss << msg << " (got " << (val) << ", expected " << (expected) << ")"; \
            result.message = oss.str(); \
            return; \
        } \
    } while (0)

#define RUN_TEST(func) \
    do { \
        TestResult result; \
        result.test_name = #func; \
        result.passed = true; \
        func(result); \
        g_results.push_back(result); \
        std::cout << "  [" << (result.passed ? "PASS" : "FAIL") << "] " \
                  << result.test_name; \
        if (!result.passed) { \
            std::cout << " - " << result.message; \
        } \
        std::cout << std::endl; \
        if (result.passed) g_passed++; else g_failed++; \
    } while (0)

// ============================================================================
// 测试用例
// ============================================================================

// 测试1: NtpTimestamp64 基本操作
void TestTimestamp64(TestResult& result) {
    NtpTimestamp64 ts(100, 0x80000000); // 100.5 秒
    TEST_ASSERT(ts.seconds == 100, "seconds field incorrect");
    TEST_ASSERT(ts.fraction == 0x80000000, "fraction field incorrect");

    double sec = ts.ToSeconds();
    TEST_ASSERT_NEAR(sec, 100.5, 1e-9, "ToSeconds incorrect");

    NtpTimestamp64 ts2 = NtpTimestamp64::FromSeconds(100.5);
    TEST_ASSERT(ts2.seconds == 100, "FromSeconds seconds incorrect");
    // 0.5 * 2^32 = 2^31 = 0x80000000
    TEST_ASSERT(ts2.fraction == 0x80000000, "FromSeconds fraction incorrect");
}

// 测试2: NtpPacket Li/Vn/Mode 字段
void TestPacketLiVnMode(TestResult& result) {
    NtpPacket packet;
    TEST_ASSERT(packet.li_vn_mode == 0, "initial li_vn_mode should be zero");

    packet.SetLiVnMode(NtpLeapIndicator::NoWarning, 4, NtpMode::Client);
    TEST_ASSERT(packet.GetLi() == NtpLeapIndicator::NoWarning, "LI field incorrect");
    TEST_ASSERT(packet.GetVn() == 4, "VN field incorrect");
    TEST_ASSERT(packet.GetMode() == NtpMode::Client, "Mode field incorrect");

    packet.SetLiVnMode(NtpLeapIndicator::LastMinute61Sec, 3, NtpMode::Server);
    TEST_ASSERT(packet.GetLi() == NtpLeapIndicator::LastMinute61Sec, "LI field (61s) incorrect");
    TEST_ASSERT(packet.GetVn() == 3, "VN field (v3) incorrect");
    TEST_ASSERT(packet.GetMode() == NtpMode::Server, "Mode field (server) incorrect");

    // 测试越界值被正确截断
    packet.SetLiVnMode(static_cast<NtpLeapIndicator>(7), 15, static_cast<NtpMode>(15));
    TEST_ASSERT(static_cast<int>(packet.GetLi()) <= 3, "LI field not truncated");
    TEST_ASSERT(packet.GetVn() <= 7, "VN field not truncated");
    TEST_ASSERT(static_cast<int>(packet.GetMode()) <= 7, "Mode field not truncated");
}

// 测试3: NTP 报文大小
void TestPacketSize(TestResult& result) {
    TEST_ASSERT(sizeof(NtpPacket) == kNtpPacketSize, "NTP packet size must be 48 bytes");
}

// 测试4: TimeUtil QPC 基本功能
void TestTimeUtilQpc(TestResult& result) {
    int64_t freq = TimeUtil::GetQpcFrequency();
    TEST_ASSERT(freq > 0, "QPC frequency should be positive");

    int64_t qpc1 = TimeUtil::GetQpcValue();
    TEST_ASSERT(qpc1 > 0, "QPC value should be positive");

    // 忙等一小段时间，验证 QPC 单调递增
    volatile int dummy = 0;
    for (int i = 0; i < 100000; ++i) {
        dummy += i;
    }

    int64_t qpc2 = TimeUtil::GetQpcValue();
    TEST_ASSERT(qpc2 > qpc1, "QPC should be monotonically increasing");
}

// 测试5: FILETIME <-> Unix 时间戳转换
void TestTimeUtilFileTimeUnix(TestResult& result) {
    // 已知时间点: 2020-01-01 00:00:00 UTC
    // Unix timestamp: 1577836800 秒 = 1577836800000000 微秒
    int64_t unix_usec = 1577836800000000LL;
    uint64_t ft = TimeUtil::UnixUsecToFileTime(unix_usec);
    TEST_ASSERT(ft > 0, "FILETIME should be positive");

    int64_t back_usec = TimeUtil::FileTimeToUnixUsec(ft);
    TEST_ASSERT_NEAR(static_cast<double>(back_usec), static_cast<double>(unix_usec), 1.0,
                     "FileTime <-> UnixUsec roundtrip error");
}

// 测试6: NTP <-> FILETIME 转换
void TestTimeUtilNtpFileTime(TestResult& result) {
    // 已知时间点: 2020-01-01 00:00:00 UTC
    // Unix: 1577836800 秒
    // NTP: 1577836800 + 2208988800 = 3786825600 秒
    uint32_t ntp_sec = 3786825600U;
    uint32_t ntp_frac = 0; // 整秒

    uint64_t ft = TimeUtil::NtpToFileTime(ntp_sec, ntp_frac);
    TEST_ASSERT(ft > 0, "NTP->FILETIME should be positive");

    // 转换回来
    uint32_t back_sec, back_frac;
    TimeUtil::FileTimeToNtp(ft, back_sec, back_frac);
    TEST_ASSERT(back_sec == ntp_sec, "NTP seconds roundtrip incorrect");

    // 测试半秒
    ntp_frac = 0x80000000; // 0.5 秒
    uint64_t ft2 = TimeUtil::NtpToFileTime(ntp_sec, ntp_frac);
    uint64_t diff = ft2 - ft;
    // 0.5 秒 = 5,000,000 (100ns 单位)
    TEST_ASSERT_NEAR(static_cast<double>(diff), 5000000.0, 1.0,
                     "NTP 0.5s conversion error (100ns units)");
}

// 测试7: QPC 到 FILETIME 转换
void TestTimeUtilQpcToFileTime(TestResult& result) {
    int64_t qpc1 = TimeUtil::GetQpcValue();
    uint64_t ft1 = TimeUtil::QpcToFileTime(qpc1);

    // 验证 QPC 时间与系统时间大致吻合（误差应小于 100ms）
    uint64_t sys_ft = TimeUtil::GetSystemTimeAsFileTime();
    int64_t diff = static_cast<int64_t>(sys_ft) - static_cast<int64_t>(ft1);
    if (diff < 0) diff = -diff;
    TEST_ASSERT(diff < 1000000, "QPC<->System time diff > 100ms"); // 100ms = 1,000,000 * 100ns
}

// 测试8: NTPClient 初始化/清理
void TestClientInit(TestResult& result) {
    NTPClient client;
    NTPClient::Error err = client.Initialize();
    TEST_ASSERT(err == NTPClient::Error::Success,
                "Initialize failed: " + client.GetLastErrorString());

    // 重复初始化应该成功
    err = client.Initialize();
    TEST_ASSERT(err == NTPClient::Error::Success,
                "Re-Initialize should succeed");

    client.Cleanup();
    // 重复清理应该安全
    client.Cleanup();
}

// 测试9: 错误参数
void TestClientInvalidParams(TestResult& result) {
    NTPClient client;
    client.Initialize();

    NTPMeasurement m;
    NTPClient::Error err = client.Query("", 123, 1000, 0, m);
    TEST_ASSERT(err == NTPClient::Error::InvalidParameter,
                "Empty server should return InvalidParameter");

    err = client.Query("test", 0, 1000, 0, m);
    TEST_ASSERT(err == NTPClient::Error::InvalidParameter,
                "Zero port should return InvalidParameter");

    client.Cleanup();
}

// 测试10: NTPMeasurement 默认值
void TestMeasurementDefault(TestResult& result) {
    NTPMeasurement m;
    TEST_ASSERT(m.t1 == 0, "t1 should be zero");
    TEST_ASSERT(m.t2 == 0, "t2 should be zero");
    TEST_ASSERT(m.t3 == 0, "t3 should be zero");
    TEST_ASSERT(m.t4 == 0, "t4 should be zero");
    TEST_ASSERT(m.offset_seconds == 0.0, "offset should be zero");
    TEST_ASSERT(m.delay_seconds == 0.0, "delay should be zero");
    TEST_ASSERT(m.is_valid == false, "is_valid should be false");
    TEST_ASSERT(m.stratum == 0, "stratum should be zero");

    std::string s = m.ToString();
    TEST_ASSERT(!s.empty(), "ToString should not be empty");
}

// 测试11: 错误码转字符串
void TestErrorToString(TestResult& result) {
    std::string s = NTPClient::ErrorToString(NTPClient::Error::Success);
    TEST_ASSERT(s == "Success", "Success error string incorrect");

    s = NTPClient::ErrorToString(NTPClient::Error::ReceiveTimeout);
    TEST_ASSERT(s == "Receive timeout", "ReceiveTimeout string incorrect");

    s = NTPClient::ErrorToString(static_cast<NTPClient::Error>(999));
    TEST_ASSERT(!s.empty(), "Unknown error string should not be empty");
}

// 测试12: 实际 NTP 服务器查询（需网络）
void TestRealNtpQuery(TestResult& result) {
    NTPClient client;
    NTPClient::Error err = client.Initialize();
    TEST_ASSERT(err == NTPClient::Error::Success,
                "Initialize failed: " + client.GetLastErrorString());

    NTPMeasurement m;
    // 尝试查询 pool.ntp.org，超时 3 秒，最多重试 2 次
    err = client.Query("pool.ntp.org", kNtpDefaultPort, 3000, 2, m);

    // 注意：网络可能不可用，所以这个测试如果失败只记录但不视为严重错误
    // 但如果成功了，需要验证结果合理性
    if (err == NTPClient::Error::Success) {
        TEST_ASSERT(m.is_valid, "measurement should be valid on success");
        TEST_ASSERT(m.stratum >= 1 && m.stratum <= 15,
                    "stratum should be in 1-15 range");
        TEST_ASSERT(m.delay_seconds >= 0, "delay should be non-negative");
        TEST_ASSERT(m.t4 > m.t1, "T4 should be after T1");
        TEST_ASSERT(m.t3 > m.t2, "T3 should be after T2");
        TEST_ASSERT(!m.server_addr.empty(), "server address should not be empty");
        TEST_ASSERT(m.server_port == kNtpDefaultPort, "server port incorrect");

        // 打印结果（调试用）
        std::cout << std::endl << "    [INFO] NTP query result:" << std::endl;
        std::cout << "      Server: " << m.server_addr << ":" << m.server_port << std::endl;
        std::cout << "      Stratum: " << static_cast<int>(m.stratum) << std::endl;
        std::cout << std::fixed << std::setprecision(6);
        std::cout << "      Offset: " << (m.offset_seconds * 1000.0) << " ms" << std::endl;
        std::cout << "      Delay: " << (m.delay_seconds * 1000.0) << " ms" << std::endl;
    } else {
        // 网络不可用，测试跳过（但不失败）
        result.message = "SKIPPED (network unavailable): " +
                         NTPClient::ErrorToString(err) +
                         " - " + client.GetLastErrorString();
        result.passed = true; // 视为通过（环境依赖）
    }

    client.Cleanup();
}

// 测试13: SleepUsec 精度
void TestSleepUsec(TestResult& result) {
    const int kTestUsec = 5000; // 5 毫秒

    int64_t start = TimeUtil::GetQpcValue();
    TimeUtil::SleepUsec(kTestUsec);
    int64_t end = TimeUtil::GetQpcValue();

    int64_t freq = TimeUtil::GetQpcFrequency();
    double elapsed_usec = static_cast<double>(end - start) / freq * 1000000.0;

    // 允许 50% 误差（Windows 睡眠精度有限）
    TEST_ASSERT(elapsed_usec >= kTestUsec * 0.5,
                "Slept too little: " + std::to_string(elapsed_usec) + " usec");
    TEST_ASSERT(elapsed_usec <= kTestUsec * 5.0,
                "Slept too much: " + std::to_string(elapsed_usec) + " usec");
}

// 测试14: NTP 短格式时间戳解析 (root_delay, root_dispersion)
void TestNtpShortFormat(TestResult& result) {
    // NTP 短格式: 16-bit 秒 + 16-bit 分数
    // 值 0x00018000 = 1.5 秒
    uint32_t short_val = 0x00018000;
    double sec = static_cast<double>(short_val >> 16) +
                 static_cast<double>(short_val & 0xFFFF) / 65536.0;
    TEST_ASSERT_NEAR(sec, 1.5, 1e-6, "NTP short format parse error");

    // 零值
    short_val = 0;
    sec = static_cast<double>(short_val >> 16) +
          static_cast<double>(short_val & 0xFFFF) / 65536.0;
    TEST_ASSERT_NEAR(sec, 0.0, 1e-9, "NTP short format zero error");
}

// 测试15: 纪元偏移常量验证
void TestEpochOffsets(TestResult& result) {
    // 验证 NTP 纪元偏移: 1900-01-01 到 1970-01-01 = 70 年
    // 70 * 365 = 25550 天 + 17 个闰日 (1904,1908,...,1968) = 25567 天
    // 25567 * 86400 = 2208988800 秒
    TEST_ASSERT(kNtpEpochOffsetSeconds == 2208988800ULL,
                "NTP epoch offset incorrect");

    // 验证 FILETIME 纪元偏移: 1601-01-01 到 1970-01-01
    // 369 年 = 134774 天... 已知值: 11644473600 秒
    // 11644473600 * 10^7 = 116444736000000000
    TEST_ASSERT(kFileTimeEpochOffset == 116444736000000000ULL,
                "FILETIME epoch offset incorrect");
}

// ============================================================================
// 主测试函数
// ============================================================================

int RunTests() {
    std::cout << std::endl;
    std::cout << "========================================" << std::endl;
    std::cout << "  MDNTP NTP Client Unit Tests" << std::endl;
    std::cout << "========================================" << std::endl;
    std::cout << std::endl;

    // 第一组: 时间戳测试
    std::cout << "[Timestamp Tests]" << std::endl;
    RUN_TEST(TestTimestamp64);
    RUN_TEST(TestEpochOffsets);
    RUN_TEST(TestNtpShortFormat);
    std::cout << std::endl;

    // 第二组: 报文结构测试
    std::cout << "[Packet Structure Tests]" << std::endl;
    RUN_TEST(TestPacketSize);
    RUN_TEST(TestPacketLiVnMode);
    RUN_TEST(TestMeasurementDefault);
    std::cout << std::endl;

    // 第三组: 时间工具测试
    std::cout << "[Time Utility Tests]" << std::endl;
    RUN_TEST(TestTimeUtilQpc);
    RUN_TEST(TestTimeUtilFileTimeUnix);
    RUN_TEST(TestTimeUtilNtpFileTime);
    RUN_TEST(TestTimeUtilQpcToFileTime);
    RUN_TEST(TestSleepUsec);
    std::cout << std::endl;

    // 第四组: 客户端测试
    std::cout << "[Client Tests]" << std::endl;
    RUN_TEST(TestErrorToString);
    RUN_TEST(TestClientInit);
    RUN_TEST(TestClientInvalidParams);
    std::cout << std::endl;

    // 第五组: 网络测试（可选）
    std::cout << "[Network Tests]" << std::endl;
    RUN_TEST(TestRealNtpQuery);
    std::cout << std::endl;

    // 汇总
    std::cout << "========================================" << std::endl;
    std::cout << "  Results: " << g_passed << " passed, " << g_failed << " failed"
              << " (" << g_results.size() << " total)" << std::endl;
    std::cout << "========================================" << std::endl;
    std::cout << std::endl;

    return g_failed == 0 ? 0 : 1;
}

int main() {
    return RunTests();
}