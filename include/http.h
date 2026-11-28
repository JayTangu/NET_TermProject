#pragma once
#include "common.h"
#include "parser.h"
#include <functional>

// HTTP 層只透過 callback 交付 metadata 與已解碼的 body，不依賴 CLI/檔案儲存。
using HeaderCallback = std::function<void(const ResponseMeta&)>;
using BodyCallback = std::function<void(const char*, std::size_t)>;

class WinsockSession {
public:
    WinsockSession();
    ~WinsockSession();
    WinsockSession(const WinsockSession&) = delete;
    WinsockSession& operator=(const WinsockSession&) = delete;
};

ResponseMeta downloadHTTP(const Url& url, const std::atomic<bool>& stop,
                          const HeaderCallback& onHeader,
                          const BodyCallback& onBody,
                          const std::function<void(const Url&)>& beforeRequest = {},
                          bool allowExternal = false, const std::string& siteHost = "");
