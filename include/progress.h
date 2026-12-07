#pragma once
#include "common.h"
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

enum class ObjectStatus { Pending, Connecting, Downloading, Completed, Failed, Skipped, Reused, Cancelled, Waiting };

struct ObjectSnapshot {
    std::string url, finalUrl, path, contentType, message;
    int depth = 0, statusCode = 0;
    ObjectStatus status = ObjectStatus::Pending;
    std::uint64_t received = 0, saved = 0;
    std::optional<std::uint64_t> total;
    bool downloaded = false;
    bool restored = false;
    double elapsed = 0, speed = 0;
    std::optional<double> percent, eta;
};

struct ProgressSnapshot {
    std::vector<ObjectSnapshot> objects;
    std::string phase;
    std::size_t completed = 0, active = 0, pending = 0, failed = 0, skipped = 0;
    std::uint64_t received = 0, saved = 0;
    double elapsed = 0, speed = 0;
};

// 網路流程只更新資料；唯一的顯示執行緒每 300ms 取得 snapshot 並輸出。
class Progress {
public:
    // 保存設定與既有累積時間，啟動唯一的顯示執行緒，定期呈現進度快照。
    explicit Progress(const Config& config, double priorElapsed = 0);
    // 確保顯示執行緒已結束；若先前已 finish，保留原本的最終狀態。
    ~Progress();
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    Progress(const Progress&) = delete;
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    Progress& operator=(const Progress&) = delete;

    // 新增等待列；已有 URL 則只更新較小深度。
    void queued(const std::string& url, int depth);
    // 改為 Connecting，記錄此物件開始時間。
    void begin(const std::string& url);
    // 更新畫面上的最終／目前目標 URL。
    void redirect(const std::string& url, const std::string& target);
    // 設為 Downloading，更新狀態碼、類型、最終 URL 與已知總長度。
    void headers(const std::string& url, const ResponseMeta& response);
    // 更新本機路徑。
    void setPath(const std::string& url, const std::filesystem::path& path);
    // 累加 body 接收量。
    void received(const std::string& url, std::size_t bytes);
    // 標記成功保存、保存容量與結束時間。
    void completed(const std::string& url, std::uint64_t saved);
    // 離線改寫後更新正式檔容量，不增加接收流量。
    void savedSize(const std::string& url, std::uint64_t saved);
    // 重建舊完成檔的畫面，標記 restored，避免重複加入本次流量。
    void restored(const std::string& url, const ResponseMeta& response,
                   const std::filesystem::path& path, std::uint64_t received, std::uint64_t saved);
    // 標示失敗與原因，記錄結束時間。已完成檔仍可能因後續改寫失敗而同時保有容量。
    void failed(const std::string& url, const std::string& reason);
    // 新增或更新政策性排除狀態。
    void skipped(const std::string& url, int depth, const std::string& reason);
    // alias 共用結果，顯示 Reused，不重複算保存檔案。
    void reused(const std::string& url, const std::string& source);
    // 表示此 alias 等待另一個工作結果，歸入 pending 而不占 active 下載數。
    void waiting(const std::string& url, const std::string& source);
    // 顯示篩除結果為 Skipped、移除輸出路徑；恢復時標記舊流量。
    void filtered(const std::string& url, const std::string& reason, bool restored = false, std::uint64_t received = 0);
    // 更新 Downloading／Placing files／Rewriting links 等階段文字。
    void phase(const std::string& value);
    // 在鎖內複製目前資料，計算每物件速度／百分比／ETA 與整體統計，回傳快照。
    ProgressSnapshot snapshot() const;
    // 設停止與結束時間、標記仍 active 的工作為 Cancelled，喚醒並 join 顯示執行緒。
    void finish(const std::string& status);

private:
    using Clock = std::chrono::steady_clock;
    struct Object {
        ObjectSnapshot data;
        std::optional<Clock::time_point> start, end;
    };
    Config config;
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::map<std::string, Object> objects;
    Clock::time_point start = Clock::now();
    std::optional<Clock::time_point> end;
    std::string currentPhase = "Downloading";
    bool stopping = false;
    double priorElapsed = 0;
    std::thread display;

    // 約每 300ms 取得快照並輸出；支援 ANSI 時刷新畫面，否則印出有變化的物件與整體統計；結束恢復 console mode／游標。
    void showProgress();
};
