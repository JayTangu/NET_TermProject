#pragma once
#include "common.h"
#include "parser.h"
#include <functional>

// HTTP 層只透過 callback 交付 metadata 與已解碼的 body，不依賴 CLI/檔案儲存。
// HeaderCallback：最終成功回應的 header 解析後呼叫一次，供外層分類、篩選與準備暫存。
// redirect 與暫時性 1xx 不透過這個 callback 當成成功物件交付。
using HeaderCallback = std::function<void(const ResponseMeta&)>;
// BodyCallback：接收中可能多次呼叫，每次 data 指向 size 個原始 bytes，可含 NUL。
// data 只供此次呼叫使用；外層若要保留原稿，必須自行複製，不能保留此指標。
// 「已解碼」指已移除 chunked framing，不表示支援 gzip 解壓縮或字元編碼轉換。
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
// url：起始 HTTP URL；此函式跟隨支援的 redirect，最後的 URL 放入回傳摘要。
// stop：唯讀參考至共用停止旗標；等待或接收時檢查，取消以 Cancelled 例外回報。
// onHeader／onBody：由呼叫端提供的接收處理，不由 HTTP 層直接存檔或印進度。
// beforeRequest：每次真正連線前呼叫（含 redirect）；供管理層去重、認領 URL 或移交工作。
// allowExternal／siteHost：是否允許外站，以及用來比較的起始 host；未提供時使用 url.host。
// 正常返回代表最終成功回應已完整接收（204 無 body）；其他錯誤或 callback 訊號向外傳遞。
// 這裡只支援 HTTP，不提供 TLS、Range 拼接或內容解壓縮；需先有有效的 WinsockSession。
ResponseMeta downloadHTTP(const Url& url, const std::atomic<bool>& stop,
                          const HeaderCallback& onHeader,
                          const BodyCallback& onBody,
                          const std::function<void(const Url&)>& beforeRequest = {},
                          bool allowExternal = false, const std::string& siteHost = "");
