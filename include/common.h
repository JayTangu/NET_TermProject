#pragma once

// 本標頭集中放置多個模組共用的設定、HTTP 回應資料與取消工具。
// #pragma once 避免同一個編譯單元重複展開此標頭；此檔沒有對應的 common.cpp。
// 下方的小函式採 inline，讓不同 .cpp 引用此標頭時可共用定義。
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

// 已有任務紀錄時採用的處理模式：
// Ask：必要時詢問使用者；新任務沒有舊紀錄時可直接開始。
// Resume：驗證並沿用成功物件，未完成物件重新下載。
// Restart：驗證後清理本任務管理的產物，再從頭下載。
enum class RunMode { Ask, Resume, Restart };

// CLI 將命令列／互動輸入整理成 Config，之後各模組使用同一組設定。
// TaskSession 可能在恢復任務時載入省略的舊設定；真正開始下載後主要唯讀使用。
struct Config {
    std::string url;
    std::filesystem::path outputDir;
    // 一般超連結最多跟隨幾層：入口為 0，a／area 連結加 1。
    // 圖片、CSS 等資源維持引用文件的深度，因此 0 仍會下載入口頁資源。
    int maxDepth = 0;
    // 是否允許下載不同 host 的內容；實際判斷及 redirect 檢查由管理／HTTP 層執行。
    bool allowExternal = false;
    RunMode mode = RunMode::Ask;
    // 記錄使用者是否「明確指定」選項，不能只靠數值判斷。
    // 例如省略 --depth 與明確指定 --depth 0，數值相同但恢復時的意義不同：
    // 省略可載入舊值；明確指定則必須與舊任務設定相符。
    bool depthProvided = false, externalProvided = false;
    // 同時下載工作上限；CLI 要求為正整數，WorkerPool 依此建立固定數量 worker。
    int maxThreads = 1;
    // 空字串表示不篩選；有值時是正規化後的單一類型，例如 jpg。
    // 類型的 MIME／副檔名比對由 filter 模組處理。
    std::string fileType;
    // 大小條件以 bytes 儲存：size > minSize，且 size <= maxSize。
    // optional 沒有值表示不限；「未設定」與「設定為 0」必須區分。
    std::optional<std::uint64_t> minSize, maxSize;
    // 與深度／外站的 Provided 標記相同，供 TaskSession 判斷載入舊值或驗證衝突。
    bool threadsProvided = false, typeProvided = false, minProvided = false, maxProvided = false;
};

// 此函式只計算路徑，不建立目錄；host／子目錄／安全檔名再由 storage 模組接上。
// filesystem::path 的 / 運算子在這裡表示拼接路徑，不是數字除法。
inline std::filesystem::path downloadDirectory(const Config& config, int depth = 0) {
    return depth == 0 ? config.outputDir : config.outputDir / ("depth_" + std::to_string(depth));
}

// HTTP 層解析後交給管理層的回應摘要，不包含完整 header 表或 body。
// body 另由 callback 分段交付，避免必須先把整個二進位檔載入記憶體。
struct ResponseMeta {
    // 例如 200；初始 0 表示尚未取得回應狀態碼。
    int statusCode = 0;
    // 伺服器的 Content-Type，供文件分類、篩選與畫面顯示。
    std::string contentType;
    // 已知 Content-Length 才有值；未知長度不等於空檔。
    // chunked 的內容由 HTTP 層解碼，最終接收量另行累計。
    std::optional<std::uint64_t> contentLength;
    // 跟隨 redirect 後的 URL，作為解析相對連結與建立本機路徑的依據。
    std::string finalUrl;
};

// 使用專用例外區分「使用者要求停止」與一般下載錯誤。
// 例外向外傳遞時，區域物件會解構並清理 socket／暫存等資源；
// 存檔及等待 worker 的工作仍由正常管理流程完成，不在 console handler 裡執行。
class Cancelled : public std::runtime_error {
public:
    // 建立取消例外的說明文字；用例外讓深層下載流程返回外層清理。
    Cancelled() : std::runtime_error("Download cancelled; incomplete file removed.") {}
};

// 網路等待、接收與管理流程在適當位置呼叫此函式，協作式檢查停止要求。
// const 參考表示此處只讀取旗標，不修改它。
// relaxed 只保證 atomic 旗標本身的安全存取；其他共享資料仍由各模組的 mutex 保護。
inline void checkCancelled(const std::atomic<bool>& stop) {
    if (stop.load(std::memory_order_relaxed)) throw Cancelled();
}
