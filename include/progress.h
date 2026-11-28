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
    explicit Progress(const Config& config, double priorElapsed = 0);
    ~Progress();
    Progress(const Progress&) = delete;
    Progress& operator=(const Progress&) = delete;

    void queued(const std::string& url, int depth);
    void begin(const std::string& url);
    void redirect(const std::string& url, const std::string& target);
    void headers(const std::string& url, const ResponseMeta& response);
    void setPath(const std::string& url, const std::filesystem::path& path);
    void received(const std::string& url, std::size_t bytes);
    void completed(const std::string& url, std::uint64_t saved);
    void savedSize(const std::string& url, std::uint64_t saved);
    void restored(const std::string& url, const ResponseMeta& response,
                   const std::filesystem::path& path, std::uint64_t received, std::uint64_t saved);
    void failed(const std::string& url, const std::string& reason);
    void skipped(const std::string& url, int depth, const std::string& reason);
    void reused(const std::string& url, const std::string& source);
    void waiting(const std::string& url, const std::string& source);
    void filtered(const std::string& url, const std::string& reason, bool restored = false, std::uint64_t received = 0);
    void phase(const std::string& value);
    ProgressSnapshot snapshot() const;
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

    void showProgress();
};
