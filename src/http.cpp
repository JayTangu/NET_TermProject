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

// 本模組的資料流：URL → DNS／TCP → 自行送出 GET → 解析狀態行與 header → 接收 body。
// Winsock 只負責傳遞 bytes；HTTP 訊息格式、長度判斷與 chunked 解碼均由本檔處理。
// HeaderCallback／BodyCallback 交回下載管理層，這裡不直接決定存檔路徑或更新畫面。
namespace {
using Clock = std::chrono::steady_clock;
// 限制 header 與單行的大小，避免格式錯誤或沒有結束符號的資料使 buffer 無限增加。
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
// 例如 URL 為 http://example.test:8080/a/index.html?q=1，送出的文字為：
// GET /a/index.html?q=1 HTTP/1.1
// Host: example.test:8080
// Connection: close
// Accept-Encoding: identity
// （空行）
// 上述每行實際以 \r\n 結束；最後的空行使 header 以 \r\n\r\n 結束。
// 這個 GET 沒有 request body，所以空行後不再附加內容，也不需要宣告 body 長度。
void sendRequest(SOCKET socket, const Url& url, const std::atomic<bool>& stop) {
    const std::string request = "GET " + url.target() + " HTTP/1.1\r\nHost: " + url.authority() +
        "\r\nConnection: close\r\nAccept-Encoding: identity\r\n\r\n";
    // sent 是已送出的前綴長度，下一次從 request.data() + sent 繼續送剩餘資料。
    // send 成功只表示這批 bytes 已交給本機網路堆疊，不表示伺服器已回覆成功。
    std::size_t sent = 0;
    // 整份 request 共用同一個送出截止時間，不因每次部分送出就重新延長。
    const auto deadline = Clock::now() + ioTimeout;
    while (sent < request.size()) {
        waitSocket(socket, true, deadline, stop);
        // 一次最多嘗試送 16KB，count 才是實際送出的數量；不能假設等於要求長度。
        int count = send(socket, request.data() + sent,
                         static_cast<int>(std::min<std::size_t>(request.size() - sent, 16384)), 0);
        if (count == SOCKET_ERROR) {
            // nonblocking socket 即使剛被判為可寫，呼叫時仍可能暫時無法送出。
            // 這種情況回到迴圈等待；其他錯誤直接回報，不把未送完的 request 當成功。
            if (WSAGetLastError() == WSAEWOULDBLOCK) continue;
            throw socketError("send failed");
        }
        if (count == 0) throw std::runtime_error("Connection closed while sending request.");
        sent += static_cast<std::size_t>(count);
    }
}

// TCP 每次 recv 的邊界與 HTTP 無關；保留尚未消耗的 bytes。
// 例如第一次收到「HTTP/1.1 200」，第二次才收到剩餘 header 與部分 body。
// 因此 readHeaders 不直接假設一次 recv 就有完整 header，而是透過 Reader 逐行消耗。
class Reader {
public:
    // 保存 socket 與停止旗標參考，準備 HTTP 接收緩衝區。
    Reader(SOCKET socket, const std::atomic<bool>& stop) : socket(socket), stop(stop) {}

    // 從 buffer 找 CRLF；沒有完整行就繼續補資料，並檢查行長與截斷。
    std::string line(std::size_t limit = maxLineBytes) {
        while (true) {
            // 只從尚未消耗的 offset 開始找 CRLF；回傳字串不包含行尾兩個 bytes。
            auto end = buffer.find("\r\n", offset);
            if (end != std::string::npos) {
                if (end - offset > limit) throw std::runtime_error("HTTP line too long.");
                auto value = buffer.substr(offset, end - offset);
                // 即使 buffer 還有其他 header 行或 body，也先保留，交給下次讀取使用。
                // 當找到的 CRLF 就在 offset 時，value 為空，代表 HTTP header 的結束空行。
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
            // sink 是外層 callback；只交付這次實際存在的內容，不含 HTTP header。
            // 精確長度可跨多次 fill；若資料已在 buffer 裡，就不必再呼叫 recv。
            sink(buffer.data() + offset, count);
            offset += count;
            size -= count;
        }
    }

    // 沒有已知長度時，持續交付資料直到正常連線關閉。
    void toClose(const BodyCallback& sink) {
        // 先交付 buffer 中讀 header 時順便收到的 body，再等待後續資料。
        // 正常 FIN 才作為結束；連線錯誤或逾時會由 fill 丟出例外。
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
    // offset 以前已被 header／body parser 用掉；以後仍是尚未處理的資料。
    std::size_t offset = 0;

    // 移除已消耗資料、等待 socket 可讀、recv() 補進 buffer；正常關閉回傳 false，錯誤丟例外。
    bool fill() {
        // 只移除已消耗的前綴，保留尚未結束的半行；新接收資料接在其後。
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
// 例如「Content-Type: text/html」回傳 {"content-type", "text/html"}。
// 欄位名稱不分大小寫；值的解讀依欄位而定，所以這裡不一律把值轉成小寫。
std::pair<std::string, std::string> parseField(const std::string& line) {
    // 以第一個冒號切分，因為值本身仍可能包含冒號，例如 Location 中的 http://。
    auto colon = line.find(':');
    if (colon == std::string::npos || colon == 0) throw std::runtime_error("Malformed HTTP field.");
    // 名稱必須由合法 token 字元組成，冒號前不能有空白。
    // 因而也不接受以空白開頭的舊式折行 header，避免把不明格式併入上一行。
    for (std::size_t i = 0; i < colon; ++i)
        if (!isToken(static_cast<unsigned char>(line[i]))) throw std::runtime_error("Invalid HTTP field name.");
    // Reader 已拿掉行尾 CRLF；欄位值中若還有其他不允許的控制字元，視為格式錯誤。
    for (std::size_t i = colon + 1; i < line.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(line[i]);
        if ((c < 32 && c != '\t') || c == 127) throw std::runtime_error("Invalid HTTP field value.");
    }
    // trim 只移除值前後的空格／tab，不改變中間內容。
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
        // 在 result * base + digit 之前檢查上限，避免先發生溢位才判斷。
        if (digit >= base || result > (std::numeric_limits<std::uint64_t>::max() - digit) / base)
            throw std::runtime_error("Invalid or overflowing HTTP length.");
        result = result * base + digit;
    }
    return result;
}

// 僅供 HTTP 層使用的完整解析結果；之後再挑必要資訊放入對外的 ResponseMeta。
struct Headers {
    // 例如 200、302；狀態行後面的 OK 等文字只作格式檢查，不用來判斷成功。
    int status = 0;
    // 名稱已轉小寫，之後統一用 content-length 等 key 查詢。
    std::map<std::string, std::string> fields;
    // 有值表示伺服器宣告 Content-Length；值為 0 仍代表「有宣告長度」。
    std::optional<std::uint64_t> length;
    // 表示要依 chunked 規則讀取 body，不是檔案內容本身有被壓縮。
    bool chunked = false;
};

// 解析狀態行與 header，處理暫時性 1xx、大小上限、重複欄位與 framing 歧義。內部 Headers 保存解析結果。
// Response 範例（每行都以 CRLF 結束）：
// HTTP/1.1 200 OK
// Content-Type: text/html
// Content-Length: 1234
// （空行）
// 後面才是 body；Content-Length 的 1234 不含狀態行、header 與結束空行。
// 此函式只讀到 header 結束，body 留在 Reader，由 downloadHTTP 決定接收方法。
Headers readHeaders(Reader& reader) {
    // total 包含每行的 CRLF；若收到多個暫時性回應，也持續累加以限制總量。
    std::size_t total = 0;
    // 1xx 是暫時性回應，例如 100 Continue，後面還要再讀最終回應。
    // 設次數上限避免無限接收 1xx；每輪重新建立 Headers，不沿用前一個回應欄位。
    for (int interim = 0; interim <= 10; ++interim) {
        Headers result;
        auto status = reader.line();
        total += status.size() + 2;
        // 狀態行採本程式支援的 HTTP/1.0 或 HTTP/1.1 格式。
        // 「HTTP/1.1 」占索引 0~8，狀態碼在 9~11，索引 12 必須是空格。
        // 先檢查最短長度，後面的索引讀取才不會越界。
        if (status.size() < 13 || (status.substr(0, 9) != "HTTP/1.1 " && status.substr(0, 9) != "HTTP/1.0 ") ||
            status[12] != ' ' || !std::isdigit(static_cast<unsigned char>(status[9])) ||
            !std::isdigit(static_cast<unsigned char>(status[10])) || !std::isdigit(static_cast<unsigned char>(status[11])))
            throw std::runtime_error("Malformed HTTP status line.");
        for (unsigned char c : status)
            if ((c < 32 && c != '\t') || c == 127) throw std::runtime_error("Invalid HTTP status line.");
        // 字元 '2' 減去 '0' 得到整數 2，再依百／十／個位組成狀態碼。
        result.status = (status[9] - '0') * 100 + (status[10] - '0') * 10 + status[11] - '0';
        if (result.status < 100 || result.status > 599) throw std::runtime_error("Invalid HTTP status code.");
        // 逐行讀取 header，空字串表示遇到 CRLF 空行，並非 TCP 已關閉。
        while (true) {
            auto line = reader.line();
            total += line.size() + 2;
            if (total > maxHeaderBytes) throw std::runtime_error("HTTP headers too large.");
            if (line.empty()) break;
            auto field = parseField(line);
            // framing 指「如何確定 body 的邊界」。長度、傳輸方式、內容編碼或
            // redirect 位置出現重複值時，本程式採嚴格拒絕，避免各處解讀不同。
            // 這是目前 parser 的處理政策，並非宣稱 HTTP 所有同名欄位都不能重複。
            auto old = result.fields.find(field.first);
            if (old != result.fields.end()) {
                if (field.first == "content-length" || field.first == "transfer-encoding" ||
                    field.first == "content-encoding" || field.first == "content-type" || field.first == "location")
                    throw std::runtime_error("Ambiguous duplicate HTTP header: " + field.first);
                // 對本程式不作特殊解讀的其餘重複欄位，以逗號合併保存。
                old->second += ", " + field.second;
            } else result.fields.insert(field);
        }
        auto length = result.fields.find("content-length");
        auto transfer = result.fields.find("transfer-encoding");
        // 同時宣告兩種 framing 時，這個實作直接拒絕，不猜測要相信哪個邊界。
        if (length != result.fields.end() && transfer != result.fields.end())
            throw std::runtime_error("Ambiguous Transfer-Encoding with Content-Length.");
        // Content-Length 是十進位非負整數；沒有此欄位時保留 nullopt。
        if (length != result.fields.end()) result.length = number(length->second, 10);
        if (transfer != result.fields.end()) {
            // 目前只支援單一 chunked，不支援其他 transfer coding 或其組合。
            if (lower(transfer->second) != "chunked") throw std::runtime_error("Unsupported Transfer-Encoding.");
            result.chunked = true;
        }
        if (result.status < 200 || result.status == 204) {
            // 本程式對無 body 的 1xx／204 採嚴格檢查，不接受長度或分塊宣告。
            // result.length 的布林判斷是在檢查「有沒有值」，即使宣告 0 也算有值。
            if (result.length || result.chunked) throw std::runtime_error("Forbidden framing on bodyless response.");
        }
        // 101 要切換協定，本 HTTP 下載器無法接續處理；其他 1xx 則繼續下一輪。
        if (result.status == 101) throw std::runtime_error("HTTP protocol switching is not supported.");
        // 這裡只確認最終回應（>=200），不表示下載成功；3xx／4xx／5xx 由外層決定。
        if (result.status >= 200) return result;
    }
    throw std::runtime_error("Too many interim HTTP responses.");
}

// 解析每段 chunk size、body、CRLF，直到 0 chunk 與 trailer；只將真正內容交給 sink。
// 例如「4\r\nWiki\r\n0\r\n\r\n」的實際內容只有 Wiki，共 4 bytes。
// chunk 長度為十六進位；每個非零 chunk 的資料後面必須另有 CRLF。
// 0 chunk 後是可選的 trailer 欄位，直到空行才表示整個 chunked body 結束。
void readChunked(Reader& reader, const BodyCallback& sink) {
    while (true) {
        auto line = reader.line();
        // 分號後是 chunk extension；本程式只驗證字元，不將 extension 當成長度或內容。
        auto semicolon = line.find(';');
        auto size = number(line.substr(0, semicolon), 16);
        if (semicolon != std::string::npos) {
            // extension 的內容不影響 body；仍拒絕控制字元。
            for (unsigned char c : line.substr(semicolon + 1))
                if ((c < 32 && c != '\t') || c == 127) throw std::runtime_error("Invalid chunk extension.");
        }
        if (size == 0) {
            // trailer 使用類似 header 的 Name: value 格式；限制大小並驗證格式。
            // 不允許它在最後改變先前已決定的 body 邊界、內容類型或編碼。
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
        // 只將 chunk 資料送到 body callback，chunk size、分隔 CRLF 和 trailer 都不寫進檔案。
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
// 每輪處理一個 URL；redirect 只更新 current，下一輪重新建連線並送 GET。
// 只有完整接收最終成功回應後才正常返回；HTTP／網路錯誤或取消會向外丟出例外。
// 外層 callback 也可丟出共用目標／篩除等流程訊號，提早停止不必再接收的工作。
ResponseMeta downloadHTTP(const Url& initial, const std::atomic<bool>& stop,
                          const HeaderCallback& onHeader, const BodyCallback& onBody,
                          const std::function<void(const Url&)>& beforeRequest,
                          bool allowExternal, const std::string& siteHost) {
    Url current = initial;
    // 站內／站外判斷固定依管理層提供的起始 host，不會跟著每次 redirect 改變。
    const std::string& originHost = siteHost.empty() ? initial.host : siteHost;
    // visited 只追蹤這次呼叫的 redirect 鏈；跨工作去重另由 beforeRequest 協調。
    std::set<std::string> visited;
    for (int redirects = 0; redirects <= 10; ++redirects) {
        checkCancelled(stop);
        if (!allowExternal && current.host != originHost)
            throw std::runtime_error("External-host request blocked: " + current.host);
        if (!visited.insert(current.str()).second) 
            throw std::runtime_error("HTTP redirect cycle.");
        // 在 DNS／TCP 前通知管理層；若已下載或已有 worker 負責，可以不再發 request。
        if (beforeRequest) 
            beforeRequest(current);
        // 這些區域物件會在 continue、return 或例外離開本輪時清理。
        // 讀完 header 時 buffer 可能已有 body，必須繼續使用同一個 Reader。
        Socket socket;
        connectServer(socket, current, stop);
        sendRequest(socket.value, current, stop);
        Reader reader(socket.value, stop);
        Headers header = readHeaders(reader);
        // 對支援的重新導向碼，Location 指定下一個目標，不把這次的回應存成目標檔案。
        // 本程式始終發 GET，跟隨這些 redirect 後也重新發 GET。
        if (header.status == 301 || header.status == 302 || header.status == 303 ||
            header.status == 307 || header.status == 308) {
            auto location = header.fields.find("location");
            if (location == header.fields.end() || location->second.empty())
                throw std::runtime_error("HTTP redirect without Location.");
            // Location 可以是 /next.html 或 ../next.html，需以這次 current 為基準解析。
            // 若目標是本程式不支援的 HTTPS，URL 解析層會明確回報，不偽裝成成功。
            Url next = resolveURL(current, location->second);
            if (!allowExternal && next.host != originHost)
                throw std::runtime_error("External-host redirect blocked: " + next.host);
            current = next;
            // 不接收此 redirect 的 body；離開本輪即關閉舊 socket，再連下一個 URL。
            continue;
        }
        if (header.status < 200 || header.status >= 300 || header.status == 206)
            throw std::runtime_error("HTTP status " + std::to_string(header.status) + " is not a complete successful response.");
        auto encoding = header.fields.find("content-encoding");
        if (encoding != header.fields.end() && lower(encoding->second) != "identity")
            throw std::runtime_error("Unsupported Content-Encoding: " + encoding->second);
        // 對外只交付管理層需要的摘要。Content-Type 告訴外層如何分類／篩選；
        // Content-Length 若缺失則保持未知，不能把它設成 0 當空檔。
        ResponseMeta meta;
        meta.statusCode = header.status;
        meta.contentLength = header.status == 204 ? std::optional<std::uint64_t>(0) : header.length;
        auto type = header.fields.find("content-type");
        if (type != header.fields.end())   
            meta.contentType = type->second;
        meta.finalUrl = current.str();
        // 先交付 header，外層才能建立暫存或判斷篩選；之後才開始交付 body。
        // 此時僅知道回應資訊，尚不能宣告 body 完整或把檔案標成成功。
        onHeader(meta);
        // 204 No Content 沒有 body，摘要明確提供長度 0，無須再呼叫接收 callback。
        if (header.status == 204) 
            return meta;
        if (header.chunked) 
            readChunked(reader, onBody);
        else if (header.length) 
            reader.exact(*header.length, onBody);
        else 
            reader.toClose(onBody);

        // 所選接收流程已完整返回，再確認取消要求，才把摘要交回管理層進行正式發布。
        checkCancelled(stop);
        return meta;
    }
    throw std::runtime_error("HTTP redirect limit exceeded (10).");
}
