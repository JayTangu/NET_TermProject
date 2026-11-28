#include "progress.h"
#include <winsock2.h>
#include <windows.h>
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace {
bool active(ObjectStatus status) {
    return status == ObjectStatus::Connecting || status == ObjectStatus::Downloading;
}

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

std::string decimal(double value) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << value;
    return text.str();
}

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

Progress::Progress(const Config& config, double priorElapsed)
    : config(config), priorElapsed(priorElapsed), display(&Progress::showProgress, this) {}
Progress::~Progress() { finish("Stopped"); }

void Progress::queued(const std::string& url, int depth) {
    std::lock_guard<std::mutex> lock(mutex);
    auto found = objects.find(url);
    if (found != objects.end()) { found->second.data.depth = std::min(found->second.data.depth, depth); return; }
    Object object;
    object.data.url = url;
    object.data.depth = depth;
    objects.emplace(url, std::move(object));
}

void Progress::begin(const std::string& url) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Connecting;
    object.start = Clock::now();
}
void Progress::redirect(const std::string& url, const std::string& target) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.finalUrl = target;
}
void Progress::headers(const std::string& url, const ResponseMeta& response) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& data = objects.at(url).data;
    data.status = ObjectStatus::Downloading;
    data.statusCode = response.statusCode;
    data.contentType = response.contentType;
    data.finalUrl = response.finalUrl;
    data.total = response.contentLength;
}
void Progress::setPath(const std::string& url, const std::filesystem::path& path) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.path = path.u8string();
}
void Progress::received(const std::string& url, std::size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.received += bytes;
}
void Progress::completed(const std::string& url, std::uint64_t saved) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Completed;
    object.data.downloaded = true;
    object.data.saved = saved;
    object.end = Clock::now();
}
void Progress::savedSize(const std::string& url, std::uint64_t saved) {
    std::lock_guard<std::mutex> lock(mutex);
    objects.at(url).data.saved = saved;
}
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
void Progress::failed(const std::string& url, const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Failed;
    object.data.message = reason;
    object.end = Clock::now();
}
void Progress::skipped(const std::string& url, int depth, const std::string& reason) {
    queued(url, depth);
    std::lock_guard<std::mutex> lock(mutex);
    auto& data = objects.at(url).data;
    data.status = ObjectStatus::Skipped;
    data.message = reason;
}
void Progress::reused(const std::string& url, const std::string& source) {
    std::lock_guard<std::mutex> lock(mutex);
    auto found = objects.find(url);
    if (found == objects.end() || found->second.data.downloaded || url == source) return;
    auto& object = found->second;
    object.data.status = ObjectStatus::Reused;
    object.data.message = "Already processed as " + source;
    object.end = Clock::now();
}
void Progress::waiting(const std::string& url, const std::string& source) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Waiting;
    object.data.message = "Waiting for " + source;
    object.end = Clock::now();
}
void Progress::filtered(const std::string& url, const std::string& reason, bool restored, std::uint64_t received) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& object = objects.at(url);
    object.data.status = ObjectStatus::Skipped;
    object.data.message = reason;
    object.data.path.clear();
    if (restored) { object.data.restored = true; object.data.received = received; }
    object.end = Clock::now();
}
void Progress::phase(const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex);
    currentPhase = value;
}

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
