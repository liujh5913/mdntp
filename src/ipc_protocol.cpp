/**
 * @file ipc_protocol.cpp
 * @brief MDNTP IPC 协议实现
 */

#define NOMINMAX
#define _WINSOCKAPI_
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include "ipc_protocol.h"
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cctype>

namespace mdntp {

// ============================================================================
// JSON 工具函数
// ============================================================================

std::string JsonEscape(const std::string& str) {
    std::ostringstream oss;
    for (char c : str) {
        switch (c) {
            case '"': oss << "\\\""; break;
            case '\\': oss << "\\\\"; break;
            case '\n': oss << "\\n"; break;
            case '\r': oss << "\\r"; break;
            case '\t': oss << "\\t"; break;
            default:
                if (c < 32 || c > 126) {
                    oss << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c);
                } else {
                    oss << c;
                }
                break;
        }
    }
    return oss.str();
}

std::string JsonUnescape(const std::string& str) {
    std::ostringstream oss;
    for (size_t i = 0; i < str.size(); ++i) {
        if (str[i] == '\\' && i + 1 < str.size()) {
            i++;
            switch (str[i]) {
                case '"': oss << '"'; break;
                case '\\': oss << '\\'; break;
                case 'n': oss << '\n'; break;
                case 'r': oss << '\r'; break;
                case 't': oss << '\t'; break;
                case 'u': {
                    if (i + 4 < str.size()) {
                        int code = std::stoi(str.substr(i + 1, 4), nullptr, 16);
                        oss << static_cast<char>(code);
                        i += 4;
                    } else {
                        oss << "\\u";
                    }
                    break;
                }
                default:
                    oss << str[i];
                    break;
            }
        } else {
            oss << str[i];
        }
    }
    return oss.str();
}

// ============================================================================
// SourceInfo
// ============================================================================

std::string SourceInfo::ToJson() const {
    std::ostringstream oss;
    oss << "{\"hostname\":\"" << JsonEscape(hostname) << "\"";
    oss << ",\"status\":\"" << JsonEscape(status) << "\"";
    oss << ",\"stratum\":" << static_cast<int>(stratum);
    oss << ",\"offset_ms\":" << std::fixed << std::setprecision(6) << offset_ms;
    oss << ",\"prev_offset_ms\":" << std::fixed << std::setprecision(6) << prev_offset_ms;
    oss << ",\"delay_ms\":" << delay_ms;
    oss << ",\"jitter_ms\":" << jitter_ms;
    oss << ",\"root_distance_ms\":" << root_distance_ms;
    oss << ",\"score\":" << std::fixed << std::setprecision(6) << score;
    oss << ",\"reach\":" << static_cast<int>(reach);
    oss << ",\"poll\":" << poll_interval;
    oss << ",\"last_rx\":" << last_rx_seconds;
    oss << "}";
    return oss.str();
}

// ============================================================================
// ClockStatusInfo
// ============================================================================

std::string ClockStatusInfo::ToJson() const {
    std::ostringstream oss;
    oss << "{\"is_synced\":" << (is_synced ? "true" : "false");
    oss << ",\"offset_ms\":" << std::fixed << std::setprecision(6) << offset_ms;
    oss << ",\"frequency_ppm\":" << frequency_ppm;
    oss << ",\"primary_source\":\"" << JsonEscape(primary_source) << "\"";
    oss << ",\"uptime_seconds\":" << static_cast<uint64_t>(uptime_seconds);
    oss << ",\"sync_count\":" << sync_count;
    oss << "}";
    return oss.str();
}

// ============================================================================
// IpcRequest
// ============================================================================

std::string IpcRequest::ToJson() const {
    std::ostringstream oss;
    oss << "{\"command\":" << static_cast<int>(command);
    if (!parameters.empty()) {
        oss << ",\"parameters\":{";
        bool first = true;
        for (const auto& p : parameters) {
            if (!first) oss << ",";
            first = false;
            oss << "\"" << JsonEscape(p.first) << "\":\"" << JsonEscape(p.second) << "\"";
        }
        oss << "}";
    }
    oss << "}";
    return oss.str();
}

IpcRequest IpcRequest::FromJson(const std::string& json_str) {
    IpcRequest req;
    req.command = IpcCommand::Unknown;

    size_t pos = json_str.find("\"command\"");
    if (pos != std::string::npos) {
        pos = json_str.find(":", pos);
        if (pos != std::string::npos) {
            pos++;
            while (pos < json_str.size() && isspace(json_str[pos])) pos++;
            int cmd_val = std::stoi(json_str.substr(pos));
            req.command = static_cast<IpcCommand>(cmd_val);
        }
    }

    pos = json_str.find("\"parameters\"");
    if (pos != std::string::npos) {
        pos = json_str.find("{", pos);
        if (pos != std::string::npos) {
            size_t end = json_str.find("}", pos);
            if (end != std::string::npos) {
                std::string params_str = json_str.substr(pos + 1, end - pos - 1);
                size_t idx = 0;
                while (idx < params_str.size()) {
                    size_t name_start = params_str.find("\"", idx);
                    if (name_start == std::string::npos) break;
                    size_t name_end = params_str.find("\"", name_start + 1);
                    if (name_end == std::string::npos) break;
                    std::string name = JsonUnescape(params_str.substr(name_start + 1, name_end - name_start - 1));

                    idx = name_end + 1;
                    size_t colon = params_str.find(":", idx);
                    if (colon == std::string::npos) break;
                    idx = colon + 1;
                    while (idx < params_str.size() && isspace(params_str[idx])) idx++;

                    size_t val_start = params_str.find("\"", idx);
                    if (val_start == std::string::npos) break;
                    size_t val_end = params_str.find("\"", val_start + 1);
                    if (val_end == std::string::npos) break;
                    std::string val = JsonUnescape(params_str.substr(val_start + 1, val_end - val_start - 1));

                    req.parameters[name] = val;
                    idx = val_end + 1;
                }
            }
        }
    }

    return req;
}

// ============================================================================
// IpcResponse
// ============================================================================

std::string IpcResponse::ToJson() const {
    std::ostringstream oss;
    oss << "{\"success\":" << (success ? "true" : "false");
    oss << ",\"error_message\":\"" << JsonEscape(error_message) << "\"";

    // 检查 data 是否已经是 JSON 对象/数组（以 { 或 [ 开头）
    bool is_raw_json = (!data.empty() && (data[0] == '{' || data[0] == '['));
    if (is_raw_json) {
        oss << ",\"data\":" << data;
    } else {
        oss << ",\"data\":\"" << JsonEscape(data) << "\"";
    }

    oss << "}";
    return oss.str();
}

IpcResponse IpcResponse::FromJson(const std::string& json_str) {
    IpcResponse resp;
    resp.success = false;

    size_t pos = json_str.find("\"success\"");
    if (pos != std::string::npos) {
        pos = json_str.find(":", pos);
        if (pos != std::string::npos) {
            pos++;
            while (pos < json_str.size() && isspace(json_str[pos])) pos++;
            resp.success = (json_str.substr(pos, 4) == "true");
        }
    }

    pos = json_str.find("\"error_message\"");
    if (pos != std::string::npos) {
        pos = json_str.find(":", pos);
        if (pos != std::string::npos) {
            pos++;
            size_t val_start = json_str.find("\"", pos);
            if (val_start != std::string::npos) {
                size_t val_end = json_str.find("\"", val_start + 1);
                if (val_end != std::string::npos) {
                    resp.error_message = JsonUnescape(json_str.substr(val_start + 1, val_end - val_start - 1));
                }
            }
        }
    }

    pos = json_str.find("\"data\"");
    if (pos != std::string::npos) {
        pos = json_str.find(":", pos);
        if (pos != std::string::npos) {
            pos++;
            while (pos < json_str.size() && isspace(json_str[pos])) pos++;

            if (pos < json_str.size() && (json_str[pos] == '{' || json_str[pos] == '[')) {
                char open = json_str[pos];
                char close = (open == '{') ? '}' : ']';
                size_t val_start = pos;
                int depth = 0;
                size_t val_end = pos;

                for (; val_end < json_str.size(); val_end++) {
                    if (json_str[val_end] == open) depth++;
                    else if (json_str[val_end] == close) {
                        depth--;
                        if (depth == 0) {
                            val_end++;
                            break;
                        }
                    }
                }

                resp.data = json_str.substr(val_start, val_end - val_start);
            } else {
                size_t val_start = json_str.find("\"", pos);
                if (val_start != std::string::npos) {
                    size_t val_end = json_str.find("\"", val_start + 1);
                    if (val_end != std::string::npos) {
                        resp.data = JsonUnescape(json_str.substr(val_start + 1, val_end - val_start - 1));
                    }
                }
            }
        }
    }

    return resp;
}

// ============================================================================
// IpcClient
// ============================================================================

IpcClient::IpcClient() : pipe_handle_(nullptr) {}

IpcClient::~IpcClient() {
    Disconnect();
}

bool IpcClient::Connect() {
    if (pipe_handle_ != nullptr) {
        Disconnect();
    }

    HANDLE h = CreateFileA(
        kPipeName,
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        0,
        nullptr
    );

    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    pipe_handle_ = h;

    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(reinterpret_cast<HANDLE>(pipe_handle_), &mode, nullptr, nullptr)) {
        Disconnect();
        return false;
    }

    return true;
}

void IpcClient::Disconnect() {
    if (pipe_handle_ != nullptr) {
        CloseHandle(reinterpret_cast<HANDLE>(pipe_handle_));
        pipe_handle_ = nullptr;
    }
}

IpcResponse IpcClient::SendRequest(const IpcRequest& request) {
    if (pipe_handle_ == nullptr) {
        IpcResponse resp;
        resp.success = false;
        resp.error_message = "Not connected to pipe";
        return resp;
    }

    std::string request_json = request.ToJson();
    DWORD bytes_written = 0;

    if (!WriteFile(reinterpret_cast<HANDLE>(pipe_handle_), request_json.c_str(), 
                   static_cast<DWORD>(request_json.size()), &bytes_written, nullptr)) {
        IpcResponse resp;
        resp.success = false;
        resp.error_message = "Failed to write to pipe";
        return resp;
    }

    char buffer[kBufferSize] = {0};
    DWORD bytes_read = 0;

    if (!ReadFile(reinterpret_cast<HANDLE>(pipe_handle_), buffer, kBufferSize - 1, &bytes_read, nullptr)) {
        IpcResponse resp;
        resp.success = false;
        resp.error_message = "Failed to read from pipe";
        return resp;
    }

    buffer[bytes_read] = '\0';
    return IpcResponse::FromJson(buffer);
}

} // namespace mdntp