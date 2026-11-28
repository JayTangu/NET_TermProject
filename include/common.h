#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

enum class RunMode { Ask, Resume, Restart };

struct Config {
    std::string url;
    std::filesystem::path outputDir;
    int maxDepth = 0;
    bool allowExternal = false;
    RunMode mode = RunMode::Ask;
    bool depthProvided = false, externalProvided = false;
    int maxThreads = 1;
    std::string fileType;
    std::optional<std::uint64_t> minSize, maxSize;
    bool threadsProvided = false, typeProvided = false, minProvided = false, maxProvided = false;
};

// 依物件的實際最小深度分流；深度 0 直接使用輸出根目錄。
inline std::filesystem::path downloadDirectory(const Config& config, int depth = 0) {
    return depth == 0 ? config.outputDir : config.outputDir / ("depth_" + std::to_string(depth));
}

struct ResponseMeta {
    int statusCode = 0;
    std::string contentType;
    std::optional<std::uint64_t> contentLength;
    std::string finalUrl;
};

class Cancelled : public std::runtime_error {
public:
    Cancelled() : std::runtime_error("Download cancelled; incomplete file removed.") {}
};

inline void checkCancelled(const std::atomic<bool>& stop) {
    if (stop.load(std::memory_order_relaxed)) throw Cancelled();
}
