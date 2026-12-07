#pragma once
#include "common.h"
#include "parser.h"
#include <functional>

// HTTP 層只透過 callback 交付 metadata 與已解碼的 body，不依賴 CLI/檔案儲存。
using HeaderCallback = std::function<void(const ResponseMeta&)>;
using BodyCallback = std::function<void(const char*, std::size_t)>;

class WinsockSession {
public:
    // 呼叫 WSAStartup() 初始化 Winsock 2.2。
    WinsockSession();
    // 以 WSACleanup() 清理 Winsock。
    ~WinsockSession();
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    WinsockSession(const WinsockSession&) = delete;
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    WinsockSession& operator=(const WinsockSession&) = delete;
};

// 統籌連線、GET、header、redirect 與 body framing，呼叫外層提供的 callback，回傳 ResponseMeta。
ResponseMeta downloadHTTP(const Url& url, const std::atomic<bool>& stop,
                          const HeaderCallback& onHeader,
                          const BodyCallback& onBody,
                          const std::function<void(const Url&)>& beforeRequest = {},
                          bool allowExternal = false, const std::string& siteHost = "");
