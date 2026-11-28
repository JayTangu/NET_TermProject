#pragma once
#include "common.h"
#include <vector>

class Progress;
class TaskSession;

struct DownloadResult {
    ResponseMeta response;
    std::filesystem::path path;
    std::uint64_t bytes = 0;
    std::uint64_t receivedBytes = 0;
    std::size_t completedFiles = 0;
    std::vector<std::string> errors, skipped;
};

DownloadResult startDownload(const Config& config, std::atomic<bool>& stop, Progress& progress, TaskSession& session);
