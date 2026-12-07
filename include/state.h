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
    // 取得輸出鎖，讀舊任務、確認 URL／參數、處理 Resume／Restart 或建立新入口工作，最後存檔。未指定模式時可呼叫 ask callback。
    TaskSession(Config& config, const std::function<RunMode()>& ask);
    SavedState state;
    StateFile files;
    bool resumed = false;
    // 更新根目錄 metadata、累積時間與接收量，serialize 後交給 StateFile::write；失敗轉成 StateError。
    void save(double elapsed, std::uint64_t totalReceived);
    // 將實際檔案轉為相對根目錄的 SavedFile，不自行寫 state。
    SavedFile record(const std::filesystem::path& path, const FileStamp& stamp) const;
private:
    // 驗證根 URL、alias 關係、最小／存放深度對應的預期路徑、正式檔與 pending write 是否一致。
    void validatePaths(const Config& config) const;
    // 處理 rename 已發生但 state 還沒更新的情況，驗證並清理登記的 .part，恢復搬移位置。
    void recoverWrites();
    // 先驗證所有管理檔，再呼叫 beforeDelete 保存意圖，最後只刪除本任務記錄的產物。
    void clearDownloads(const std::function<void()>& beforeDelete);
};
