#pragma once
#include "common.h"
#include "storage.h"
#include <map>
#include <vector>

// Explored 保存篩除物件的探索結果，與未曾抓取的政策性 Skipped 分開。
enum class SavedStatus { Pending, Running, Completed, Failed, Skipped, Alias, Explored };
enum class WriteKind { Download, Original, Rewrite };

struct SavedFile {
    std::filesystem::path path; // 相對於任務輸出根目錄。
    FileStamp stamp;
};
struct SavedWrite {
    SavedFile part;
    std::filesystem::path target;
    WriteKind kind = WriteKind::Download;
    bool ready = false; // 完整資料與 framing 已驗證，尚待／已做 rename。
};
struct SavedTask {
    std::string url, aliasOf, source, error;
    int depth = 0, storedDepth = 0, originalDepth = 0;
    int moveDepth = -1;
    SavedStatus status = SavedStatus::Pending;
    ResponseMeta response;
    std::uint64_t received = 0;
    std::vector<std::string> aliases;
    std::optional<SavedFile> file, original;
    std::optional<SavedWrite> writing;
};
struct SavedState {
    std::string url;
    std::string outputDirectory;
    int maxDepth = 0;
    bool allowExternal = false;
    int maxThreads = 1;
    std::string fileType;
    std::optional<std::uint64_t> minSize, maxSize;
    double elapsed = 0;
    std::uint64_t totalReceived = 0;
    bool restarting = false;
    std::map<std::string, SavedTask> tasks;
};

class StateError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class TaskSession {
public:
    TaskSession(Config& config, const std::function<RunMode()>& ask);
    SavedState state;
    StateFile files;
    bool resumed = false;
    void save(double elapsed, std::uint64_t totalReceived);
    SavedFile record(const std::filesystem::path& path, const FileStamp& stamp) const;
private:
    void validatePaths(const Config& config) const;
    void recoverWrites();
    void clearDownloads(const std::function<void()>& beforeDelete);
};
