#include "http.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t maxHeaderBytes = 64 * 1024;
constexpr std::size_t maxLineBytes = 8192;
constexpr auto connectTimeout = std::chrono::seconds(10);
constexpr auto ioTimeout = std::chrono::seconds(15);

// 將操作名稱與 WSAGetLastError() 組成例外。
std::runtime_error socketError(const std::string& action) {
    return std::runtime_error(action + " (Winsock error " + std::to_string(WSAGetLastError()) + ").");
}

class Socket {
public:
    SOCKET value = INVALID_SOCKET;
    // 若有有效 socket，自動 closesocket()。
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
    // 建立尚未持有有效 socket 的管理物件。
    Socket() = default;
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    Socket(const Socket&) = delete;
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    Socket& operator=(const Socket&) = delete;
    // 先關閉舊 socket，再接管新的 socket，供逐一嘗試伺服器位址使用。
    void reset(SOCKET next) {
        if (value != INVALID_SOCKET) closesocket(value);
        value = next;
    }
};

// 所有 socket 保持 nonblocking，每 100ms 檢查取消旗標，且各階段有截止時間。
void waitSocket(SOCKET socket, bool writing, Clock::time_point deadline,
                const std::atomic<bool>& stop) {
    while (true) {
        checkCancelled(stop);
        if (Clock::now() >= deadline) throw std::runtime_error("Socket timeout.");
        fd_set ready, errors;
        FD_ZERO(&ready); FD_SET(socket, &ready);
        FD_ZERO(&errors); FD_SET(socket, &errors);
        timeval timeout{0, 100000};
        int result = select(0, writing ? nullptr : &ready, writing ? &ready : nullptr, &errors, &timeout);
        if (result == SOCKET_ERROR) throw socketError("select failed");
        if (result > 0) return; // connect 的實際錯誤由 SO_ERROR 檢查。
    }
}

// 解析 DNS、逐一嘗試位址、建立 nonblocking TCP socket、等待連線結果並讀取 SO_ERROR。
void connectServer(Socket& socket, const Url& url, const std::atomic<bool>& stop) {
    checkCancelled(stop);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* raw = nullptr;
    // getaddrinfo 為同步 DNS；其 OS resolver 等待時間不受 socket timeout 控制。
    int result = getaddrinfo(url.host.c_str(), std::to_string(url.port).c_str(), &hints, &raw);
    if (result != 0) throw std::runtime_error("DNS resolution failed (" + std::to_string(result) + ").");
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(raw, freeaddrinfo);
    const auto deadline = Clock::now() + connectTimeout;
    int lastError = 0;
    for (addrinfo* address = raw; address; address = address->ai_next) {
        checkCancelled(stop);
        socket.reset(::socket(address->ai_family, address->ai_socktype, address->ai_protocol));
        if (socket.value == INVALID_SOCKET) { lastError = WSAGetLastError(); continue; }
        u_long nonblocking = 1;
        if (ioctlsocket(socket.value, FIONBIO, &nonblocking) != 0) throw socketError("ioctlsocket failed");
        result = connect(socket.value, address->ai_addr, static_cast<int>(address->ai_addrlen));
        if (result == 0) return;
        int error = WSAGetLastError();
        if (error != WSAEWOULDBLOCK && error != WSAEINPROGRESS) { lastError = error; continue; }
        waitSocket(socket.value, true, deadline, stop);
        int connectError = 0;
        int size = sizeof(connectError);
        if (getsockopt(socket.value, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&connectError), &size) != 0)
            lastError = WSAGetLastError();
        else if (connectError == 0) return;
        else lastError = connectError;
    }
    throw std::runtime_error("Unable to connect to " + url.authority() +
                             " (Winsock error " + std::to_string(lastError) + ").");
}

// 自行產生 GET 與 CRLF；循環 send()，處理一次只送出部分資料。
void sendRequest(SOCKET socket, const Url& url, const std::atomic<bool>& stop) {
    const std::string request = "GET " + url.target() + " HTTP/1.1\r\nHost: " + url.authority() +
        "\r\nConnection: close\r\nAccept-Encoding: identity\r\n\r\n";
    std::size_t sent = 0;
    const auto deadline = Clock::now() + ioTimeout;
    while (sent < request.size()) {
        waitSocket(socket, true, deadline, stop);
        int count = send(socket, request.data() + sent,
                         static_cast<int>(std::min<std::size_t>(request.size() - sent, 16384)), 0);
        if (count == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEWOULDBLOCK) continue;
            throw socketError("send failed");
        }
        if (count == 0) throw std::runtime_error("Connection closed while sending request.");
        sent += static_cast<std::size_t>(count);
    }
}

// TCP 每次 recv 的邊界與 HTTP 無關；保留尚未消耗的 bytes。
class Reader {
public:
    // 保存 socket 與停止旗標參考，準備 HTTP 接收緩衝區。
    Reader(SOCKET socket, const std::atomic<bool>& stop) : socket(socket), stop(stop) {}

    // 從 buffer 找 CRLF；沒有完整行就繼續補資料，並檢查行長與截斷。
    std::string line(std::size_t limit = maxLineBytes) {
        while (true) {
            auto end = buffer.find("\r\n", offset);
            if (end != std::string::npos) {
                if (end - offset > limit) throw std::runtime_error("HTTP line too long.");
                auto value = buffer.substr(offset, end - offset);
                offset = end + 2;
                return value;
            }
            if (buffer.size() - offset > limit) throw std::runtime_error("HTTP line too long.");
            if (!fill()) throw std::runtime_error("Truncated HTTP header/chunk line.");
        }
    }

    // 精確交付指定數量 bytes 給 body callback；提前關閉視為截斷。
    void exact(std::uint64_t size, const BodyCallback& sink) {
        while (size > 0) {
            checkCancelled(stop);
            if (offset == buffer.size() && !fill()) throw std::runtime_error("Truncated HTTP body.");
            auto count = static_cast<std::size_t>(std::min<std::uint64_t>(size, buffer.size() - offset));
            sink(buffer.data() + offset, count);
            offset += count;
            size -= count;
        }
    }

    // 沒有已知長度時，持續交付資料直到正常連線關閉。
    void toClose(const BodyCallback& sink) {
        do {
            checkCancelled(stop);
            if (offset < buffer.size()) sink(buffer.data() + offset, buffer.size() - offset);
            offset = buffer.size();
        } while (fill());
    }

private:
    SOCKET socket;
    const std::atomic<bool>& stop;
    std::string buffer;
    std::size_t offset = 0;

    // 移除已消耗資料、等待 socket 可讀、recv() 補進 buffer；正常關閉回傳 false，錯誤丟例外。
    bool fill() {
        buffer.erase(0, offset);
        offset = 0;
        const auto deadline = Clock::now() + ioTimeout;
        while (true) {
            waitSocket(socket, false, deadline, stop);
            std::array<char, 16384> data{};
            int count = recv(socket, data.data(), static_cast<int>(data.size()), 0);
            if (count == SOCKET_ERROR) {
                if (WSAGetLastError() == WSAEWOULDBLOCK) continue;
                throw socketError("recv failed");
            }
            if (count == 0) return false; // 只有正常 FIN 可結束 close-delimited body。
            buffer.append(data.data(), static_cast<std::size_t>(count));
            return true;
        }
    }
};

// 將 header 名稱等文字轉小寫。
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
// 去掉欄位值前後的空白與 tab。
std::string trim(const std::string& value) {
    auto first = value.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}
// 判斷字元能否出現在 HTTP 欄位名稱。
bool isToken(unsigned char c) {
    return std::isalnum(c) || std::string("!#$%&'*+-.^_`|~").find(c) != std::string::npos;
}
// 將 Name: value 拆成名稱和值，驗證字元、名稱轉小寫。
std::pair<std::string, std::string> parseField(const std::string& line) {
    auto colon = line.find(':');
    if (colon == std::string::npos || colon == 0) throw std::runtime_error("Malformed HTTP field.");
    for (std::size_t i = 0; i < colon; ++i)
        if (!isToken(static_cast<unsigned char>(line[i]))) throw std::runtime_error("Invalid HTTP field name.");
    for (std::size_t i = colon + 1; i < line.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(line[i]);
        if ((c < 32 && c != '\t') || c == 127) throw std::runtime_error("Invalid HTTP field value.");
    }
    return {lower(line.substr(0, colon)), trim(line.substr(colon + 1))};
}

// 解析十進位 Content-Length 或十六進位 chunk size，檢查格式與溢位。
std::uint64_t number(const std::string& value, unsigned base) {
    if (value.empty()) throw std::runtime_error("Empty HTTP length.");
    std::uint64_t result = 0;
    for (unsigned char c : value) {
        unsigned digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else throw std::runtime_error("Invalid HTTP length.");
        if (digit >= base || result > (std::numeric_limits<std::uint64_t>::max() - digit) / base)
            throw std::runtime_error("Invalid or overflowing HTTP length.");
        result = result * base + digit;
    }
    return result;
}

struct Headers {
    int status = 0;
    std::map<std::string, std::string> fields;
    std::optional<std::uint64_t> length;
    bool chunked = false;
};

// 解析狀態行與 header，處理暫時性 1xx、大小上限、重複欄位與 framing 歧義。內部 Headers 保存解析結果。
Headers readHeaders(Reader& reader) {
    std::size_t total = 0;
    for (int interim = 0; interim <= 10; ++interim) {
        Headers result;
        auto status = reader.line();
        total += status.size() + 2;
        if (status.size() < 13 || (status.substr(0, 9) != "HTTP/1.1 " && status.substr(0, 9) != "HTTP/1.0 ") ||
            status[12] != ' ' || !std::isdigit(static_cast<unsigned char>(status[9])) ||
            !std::isdigit(static_cast<unsigned char>(status[10])) || !std::isdigit(static_cast<unsigned char>(status[11])))
            throw std::runtime_error("Malformed HTTP status line.");
        for (unsigned char c : status)
            if ((c < 32 && c != '\t') || c == 127) throw std::runtime_error("Invalid HTTP status line.");
        result.status = (status[9] - '0') * 100 + (status[10] - '0') * 10 + status[11] - '0';
        if (result.status < 100 || result.status > 599) throw std::runtime_error("Invalid HTTP status code.");
        while (true) {
            auto line = reader.line();
            total += line.size() + 2;
            if (total > maxHeaderBytes) throw std::runtime_error("HTTP headers too large.");
            if (line.empty()) break;
            auto field = parseField(line);
            // 對會影響 framing/解碼/redirect 的重複欄位採嚴格拒絕，避免歧義。
            auto old = result.fields.find(field.first);
            if (old != result.fields.end()) {
                if (field.first == "content-length" || field.first == "transfer-encoding" ||
                    field.first == "content-encoding" || field.first == "content-type" || field.first == "location")
                    throw std::runtime_error("Ambiguous duplicate HTTP header: " + field.first);
                old->second += ", " + field.second;
            } else result.fields.insert(field);
        }
        auto length = result.fields.find("content-length");
        auto transfer = result.fields.find("transfer-encoding");
        if (length != result.fields.end() && transfer != result.fields.end())
            throw std::runtime_error("Ambiguous Transfer-Encoding with Content-Length.");
        if (length != result.fields.end()) result.length = number(length->second, 10);
        if (transfer != result.fields.end()) {
            if (lower(transfer->second) != "chunked") throw std::runtime_error("Unsupported Transfer-Encoding.");
            result.chunked = true;
        }
        if (result.status < 200 || result.status == 204) {
            if (result.length || result.chunked) throw std::runtime_error("Forbidden framing on bodyless response.");
        }
        if (result.status == 101) throw std::runtime_error("HTTP protocol switching is not supported.");
        if (result.status >= 200) return result;
    }
    throw std::runtime_error("Too many interim HTTP responses.");
}

// 解析每段 chunk size、body、CRLF，直到 0 chunk 與 trailer；只將真正內容交給 sink。
void readChunked(Reader& reader, const BodyCallback& sink) {
    while (true) {
        auto line = reader.line();
        auto semicolon = line.find(';');
        auto size = number(line.substr(0, semicolon), 16);
        if (semicolon != std::string::npos) {
            // extension 的內容不影響 body；仍拒絕控制字元。
            for (unsigned char c : line.substr(semicolon + 1))
                if ((c < 32 && c != '\t') || c == 127) throw std::runtime_error("Invalid chunk extension.");
        }
        if (size == 0) {
            std::size_t trailerBytes = 0;
            while (true) {
                auto trailer = reader.line();
                trailerBytes += trailer.size() + 2;
                if (trailerBytes > maxHeaderBytes) throw std::runtime_error("HTTP trailers too large.");
                if (trailer.empty()) return;
                auto field = parseField(trailer);
                if (field.first == "content-length" || field.first == "transfer-encoding" ||
                    field.first == "content-encoding" || field.first == "content-type" || field.first == "host")
                    throw std::runtime_error("Forbidden framing/representation field in trailer.");
            }
        }
        reader.exact(size, sink);
        std::string ending;
        // 收集 chunk body 後的兩個 bytes，交由下一行驗證是否為必要的 CRLF。
        reader.exact(2, [&](const char* data, std::size_t count) { ending.append(data, count); });
        if (ending != "\r\n") throw std::runtime_error("Missing CRLF after HTTP chunk.");
    }
}
} // namespace

// 呼叫 WSAStartup() 初始化 Winsock 2.2。
WinsockSession::WinsockSession() {
    WSADATA data{};
    int result = WSAStartup(MAKEWORD(2, 2), &data);
    if (result != 0) throw std::runtime_error("WSAStartup failed (" + std::to_string(result) + ").");
}
// 以 WSACleanup() 清理 Winsock。
WinsockSession::~WinsockSession() { WSACleanup(); }

// 統籌連線、GET、header、redirect 與 body framing，呼叫外層提供的 callback，回傳 ResponseMeta。
ResponseMeta downloadHTTP(const Url& initial, const std::atomic<bool>& stop,
                          const HeaderCallback& onHeader, const BodyCallback& onBody,
                          const std::function<void(const Url&)>& beforeRequest,
                          bool allowExternal, const std::string& siteHost) {
    Url current = initial;
    const std::string& originHost = siteHost.empty() ? initial.host : siteHost;
    std::set<std::string> visited;
    for (int redirects = 0; redirects <= 10; ++redirects) {
        checkCancelled(stop);
        if (!allowExternal && current.host != originHost)
            throw std::runtime_error("External-host request blocked: " + current.host);
        if (!visited.insert(current.str()).second) 
            throw std::runtime_error("HTTP redirect cycle.");
        if (beforeRequest) 
            beforeRequest(current);
        Socket socket;
        connectServer(socket, current, stop);
        sendRequest(socket.value, current, stop);
        Reader reader(socket.value, stop);
        Headers header = readHeaders(reader);
        if (header.status == 301 || header.status == 302 || header.status == 303 ||
            header.status == 307 || header.status == 308) {
            auto location = header.fields.find("location");
            if (location == header.fields.end() || location->second.empty())
                throw std::runtime_error("HTTP redirect without Location.");
            Url next = resolveURL(current, location->second);
            if (!allowExternal && next.host != originHost)
                throw std::runtime_error("External-host redirect blocked: " + next.host);
            current = next;
            continue;
        }
        if (header.status < 200 || header.status >= 300 || header.status == 206)
            throw std::runtime_error("HTTP status " + std::to_string(header.status) + " is not a complete successful response.");
        auto encoding = header.fields.find("content-encoding");
        if (encoding != header.fields.end() && lower(encoding->second) != "identity")
            throw std::runtime_error("Unsupported Content-Encoding: " + encoding->second);
        ResponseMeta meta;
        meta.statusCode = header.status;
        meta.contentLength = header.status == 204 ? std::optional<std::uint64_t>(0) : header.length;
        auto type = header.fields.find("content-type");
        if (type != header.fields.end())   
            meta.contentType = type->second;
        meta.finalUrl = current.str();
        onHeader(meta);
        if (header.status == 204) 
            return meta;
        if (header.chunked) 
            readChunked(reader, onBody);
        else if (header.length) 
            reader.exact(*header.length, onBody);
        else 
            reader.toClose(onBody);

        checkCancelled(stop);
        return meta;
    }
    throw std::runtime_error("HTTP redirect limit exceeded (10).");
}
