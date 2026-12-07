#include "progress.h"
#include <winsock2.h>
#include <windows.h>
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace {
// Connecting／Downloading 才算目前 active。
bool active(ObjectStatus status) {
    return status == ObjectStatus::Connecting || status == ObjectStatus::Downloading;
}

// 將狀態 enum 轉成畫面文字。
const char* statusName(ObjectStatus status) {
    switch (status) {
    case ObjectStatus::Pending: return "Pending";
    case ObjectStatus::Connecting: return "Connecting";
    case ObjectStatus::Downloading: return "Downloading";
    case ObjectStatus::Completed: return "Completed";
    case ObjectStatus::Failed: return "Failed";
    case ObjectStatus::Skipped: return "Skipped";
    case ObjectStatus::Reused: return "Reused";
    case ObjectStatus::Cancelled: return "Cancelled";
    case ObjectStatus::Waiting: return "Waiting";
    }
    return "Unknown";
}

// 格式化為一位小數字串。
std::string decimal(double value) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << value;
    return text.str();
}

// 組成一個物件的 URL、檔名、HTTP、類型、bytes、進度、速度、ETA 與訊息。
std::string objectText(const ObjectSnapshot& object) {
    std::ostringstream text;
    text << '[' << statusName(object.status) << "] depth=" << object.depth << " URL: " << object.url << '\n';
    text << "  File: " << (object.path.empty() ? "N/A" : std::filesystem::u8path(object.path).filename().u8string())
         << " | HTTP: " << (object.statusCode ? std::to_string(object.statusCode) : "N/A")
         << " | Type: " << (object.contentType.empty() ? "N/A" : object.contentType) << '\n';
    text << "  Bytes: " << object.received << '/' << (object.total ? std::to_string(*object.total) : "N/A")
         << " | Progress: " << (object.percent ? decimal(*object.percent) + "%" : "N/A")
         << " | Speed: " << decimal(object.speed) << " B/s"
         << " | ETA: " << (object.eta ? decimal(*object.eta) + "s" : "N/A");
    if (!object.message.empty()) text << " | " << object.message;
    if (!object.finalUrl.empty() && object.finalUrl != object.url) text << " | Final URL: " << object.finalUrl;
    return text.str();
}

// 組成整體 files、saved、received、elapsed、active／pending 等統計行。
std::string overallText(const ProgressSnapshot& state) {
    std::ostringstream text;
    text << "OVERALL files=" << state.completed << " saved=" << state.saved << "B received=" << state.received
         << "B elapsed=" << decimal(state.elapsed) << "s speed=" << decimal(state.speed)
         << "B/s active=" << state.active << " pending=" << state.pending << " errors=" << state.failed
         << " skipped=" << state.skipped << " phase=" << state.phase;
    return text.str();
}

// 以 byte 截短會比中文字的顯示寬度更保守；保留完整 UTF-8 code point。
std::string fit(const std::string& line, std::size_t width) {
    if (line.size() <= width) return line;
    if (width < 4) return {};
    auto count = width - 3;
    while (count > 0 && (static_cast<unsigned char>(line[count]) & 0xc0) == 0x80) --count;
    return line.substr(0, count) + "...";
}
} // namespace

// 保存設定與既有累積時間，啟動唯一的顯示執行緒，定期呈現進度快照。
Progress::Progress(const Config& config, double priorElapsed)
    : config(config), priorElapsed(priorElapsed), display(&Progress::showProgress, this) {}
// 確保顯示執行緒已結束；若先前已 finish，保留原本的最終狀態。
Progress::~Progress() { finish("Stopped"); }

// 新增等待列；已有 URL 則只更新較小深度。
void Progress::queued(const std::string& url, int depth) {
    std::lock_guard<std::mutex> lock(mutex);
    auto found = objects.find(url);
    if (found != objects.end()) { found->second.data.depth = std::min(found->second.data.depth, depth); return; }
    Object object;
    object.data.url = url;
    object.data.depth = depth;
    objects.emplace(url, std::move(object));
}

// 改為 Connecting，記錄此物件開始時間。
void Progress::begin(const std::string& url) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Connecting;
    object.start = Clock::now();
}
// 更新畫面上的最終／目前目標 URL。
void Progress::redirect(const std::string& url, const std::string& target) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.finalUrl = target;
}
// 設為 Downloading，更新狀態碼、類型、最終 URL 與已知總長度。
void Progress::headers(const std::string& url, const ResponseMeta& response) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& data = objects.at(url).data;
    data.status = ObjectStatus::Downloading;
    data.statusCode = response.statusCode;
    data.contentType = response.contentType;
    data.finalUrl = response.finalUrl;
    data.total = response.contentLength;
}
// 更新本機路徑。
void Progress::setPath(const std::string& url, const std::filesystem::path& path) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.path = path.u8string();
}
// 累加 body 接收量。
void Progress::received(const std::string& url, std::size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.received += bytes;
}
// 標記成功保存、保存容量與結束時間。
void Progress::completed(const std::string& url, std::uint64_t saved) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Completed;
    object.data.downloaded = true;
    object.data.saved = saved;
    object.end = Clock::now();
}
// 離線改寫後更新正式檔容量，不增加接收流量。
void Progress::savedSize(const std::string& url, std::uint64_t saved) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.saved = saved;
}
// 重建舊完成檔的畫面，標記 restored，避免重複加入本次流量。
void Progress::restored(const std::string& url, const ResponseMeta& response,
                        const std::filesystem::path& path, std::uint64_t received, std::uint64_t saved) {
    headers(url, response);
    setPath(url, path);
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Completed;
    object.data.downloaded = object.data.restored = true;
    object.data.received = received;
    object.data.saved = saved;
    object.data.message = "Restored (no HTTP request)";
}
// 標示失敗與原因，記錄結束時間。已完成檔仍可能因後續改寫失敗而同時保有容量。
void Progress::failed(const std::string& url, const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Failed;
    object.data.message = reason;
    object.end = Clock::now();
}
// 新增或更新政策性排除狀態。
void Progress::skipped(const std::string& url, int depth, const std::string& reason) {
    queued(url, depth);
    std::lock_guard<std::mutex> lock(mutex);
    auto& data = objects.at(url).data;
    data.status = ObjectStatus::Skipped;
    data.message = reason;
}
// alias 共用結果，顯示 Reused，不重複算保存檔案。
void Progress::reused(const std::string& url, const std::string& source) {
    std::lock_guard<std::mutex> lock(mutex);
    auto found = objects.find(url);
    if (found == objects.end() || found->second.data.downloaded || url == source) return;
    auto& object = found->second;
    object.data.status = ObjectStatus::Reused;
    object.data.message = "Already processed as " + source;
    object.end = Clock::now();
}
// 表示此 alias 等待另一個工作結果，歸入 pending 而不占 active 下載數。
void Progress::waiting(const std::string& url, const std::string& source) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Waiting;
    object.data.message = "Waiting for " + source;
    object.end = Clock::now();
}
// 顯示篩除結果為 Skipped、移除輸出路徑；恢復時標記舊流量。
void Progress::filtered(const std::string& url, const std::string& reason, bool restored, std::uint64_t received) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Skipped;
    object.data.message = reason;
    object.data.path.clear();
    if (restored) { object.data.restored = true; object.data.received = received; }
    object.end = Clock::now();
}
// 更新 Downloading／Placing files／Rewriting links 等階段文字。
void Progress::phase(const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex);
    currentPhase = value;
}

// 在鎖內複製目前資料，計算每物件速度／百分比／ETA 與整體統計，回傳快照。
ProgressSnapshot Progress::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex);
    ProgressSnapshot state;
    const auto now = end.value_or(Clock::now());
    double currentElapsed = std::chrono::duration<double>(now - start).count();
    state.elapsed = priorElapsed + currentElapsed;
    state.phase = currentPhase;
    for (const auto& entry : objects) {
        auto data = entry.second.data;
        if (entry.second.start) data.elapsed = std::chrono::duration<double>(entry.second.end.value_or(now) - *entry.second.start).count();
        data.speed = data.elapsed > 0 ? data.received / data.elapsed : 0;
        if (data.total) {
            data.percent = *data.total == 0 ? 100 : std::min(100.0, 100.0 * data.received / *data.total);
            if (data.status == ObjectStatus::Completed) data.eta = 0;
            else if (data.status == ObjectStatus::Downloading && data.speed > 0)
                data.eta = static_cast<double>(*data.total - std::min(data.received, *data.total)) / data.speed;
        }
        if (data.downloaded) { ++state.completed; state.saved += data.saved; }
        if (!data.restored) state.received += data.received;
        if (active(data.status)) ++state.active;
        if (data.status == ObjectStatus::Pending || data.status == ObjectStatus::Waiting) ++state.pending;
        if (data.status == ObjectStatus::Failed) ++state.failed;
        if (data.status == ObjectStatus::Skipped) ++state.skipped;
        state.objects.push_back(std::move(data));
    }
    state.speed = currentElapsed > 0 ? state.received / currentElapsed : 0;
    return state;
}

// 設停止與結束時間、標記仍 active 的工作為 Cancelled，喚醒並 join 顯示執行緒。
void Progress::finish(const std::string& status) {
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!stopping) {
            stopping = true;
            end = Clock::now();
            currentPhase = status;
            for (auto& entry : objects) if (active(entry.second.data.status)) {
                entry.second.data.status = ObjectStatus::Cancelled;
                entry.second.end = *end;
            }
        }
    }
    wake.notify_all();
    if (display.joinable()) display.join();
}

// 約每 300ms 取得快照並輸出；支援 ANSI 時刷新畫面，否則印出有變化的物件與整體統計；結束恢復 console mode／游標。
void Progress::showProgress() {
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD originalMode = 0;
    bool ansi = GetConsoleMode(output, &originalMode) &&
                SetConsoleMode(output, originalMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    if (ansi) std::cout << "\x1b[2J\x1b[?25l";
    std::map<std::string, std::string> previous;
    while (true) {
        bool last;
        {
            std::unique_lock<std::mutex> lock(mutex);
            last = stopping;
        }
        auto state = snapshot();
        if (ansi && !last) {
            CONSOLE_SCREEN_BUFFER_INFO info{};
            std::size_t width = 100, height = 24;
            if (GetConsoleScreenBufferInfo(output, &info)) {
                width = std::max<SHORT>(1, info.srWindow.Right - info.srWindow.Left);
                height = std::max<SHORT>(8, info.srWindow.Bottom - info.srWindow.Top + 1);
            }
            std::cout << "\x1b[H" << fit("Website Downloader | max-depth=" + std::to_string(config.maxDepth) +
                          " | external=" + (config.allowExternal ? "yes" : "no"), width) << '\n';
            std::cout << fit("Output: " + downloadDirectory(config).u8string(), width) << '\n';
            std::cout << fit("Files: " + std::to_string(state.completed) + " | Saved: " + std::to_string(state.saved) +
                          " B | Received: " + std::to_string(state.received) + " B | Elapsed: " + decimal(state.elapsed) + "s", width) << '\n';
            std::cout << fit("Active: " + std::to_string(state.active) + " | Pending: " + std::to_string(state.pending) +
                          " | Errors: " + std::to_string(state.failed) + " | Skipped: " + std::to_string(state.skipped), width) << '\n';
            std::cout << fit("Speed: " + decimal(state.speed) + " B/s | " + state.phase, width) << "\n\n";
            std::vector<const ObjectSnapshot*> visible;
            auto limit = (height - 7) / 3;
            for (const auto& object : state.objects) if (active(object.status) && visible.size() < limit) visible.push_back(&object);
            for (auto it = state.objects.rbegin(); it != state.objects.rend() && visible.size() < limit; ++it)
                if (!active(it->status)) visible.push_back(&*it);
            for (auto object : visible) {
                std::istringstream lines(objectText(*object));
                std::string line;
                while (std::getline(lines, line)) std::cout << fit(line, width) << '\n';
            }
            std::cout << "\x1b[J";
        } else {
            if (ansi) std::cout << "\x1b[H\x1b[J";
            for (const auto& object : state.objects) {
                auto text = objectText(object);
                if (ansi || previous[object.url] != text) std::cout << text << '\n';
                previous[object.url] = std::move(text);
            }
            std::cout << overallText(state) << '\n';
        }
        std::cout << std::flush;
        if (last) break;
        std::unique_lock<std::mutex> lock(mutex);
        wake.wait_for(lock, std::chrono::milliseconds(300), [&] { return stopping; });
    }
    if (ansi) {
        std::cout << "\x1b[?25h" << std::flush;
        SetConsoleMode(output, originalMode);
    }
}
