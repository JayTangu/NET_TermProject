#include "state.h"
#include <cmath>
#include <iomanip>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
namespace {
// 將檔案大小、指紋、volume 與 index 寫入文字串流。
void writeStamp(std::ostream& out, const FileStamp& value) {
    out << value.size << ' ' << value.hash << ' ' << value.volume << ' ' << value.indexHigh << ' ' << value.indexLow;
}
// 反向解析 FileStamp，缺欄位或格式不對就報錯。
FileStamp readStamp(std::istream& in) {
    FileStamp value;
    if (!(in >> value.size >> value.hash >> value.volume >> value.indexHigh >> value.indexLow))
        throw StateError("Invalid file stamp in state.");
    return value;
}
// 保存是否有檔案紀錄；有則寫入相對路徑與 stamp。這是自訂小寫函式，和 Win32 的 WriteFile 不同。
void writeFile(std::ostream& out, const std::optional<SavedFile>& value) {
    out << static_cast<bool>(value);
    if (value) { out << ' ' << std::quoted(value->path.generic_u8string()) << ' '; writeStamp(out, value->stamp); }
    out << '\n';
}
// 反向解析可選的 SavedFile；不是直接開磁碟檔案。
std::optional<SavedFile> readFile(std::istream& in) {
    int present;
    if (!(in >> present) || (present != 0 && present != 1)) throw StateError("Invalid file record in state.");
    if (!present) return std::nullopt;
    std::string path;
    if (!(in >> std::quoted(path))) throw StateError("Missing file path in state.");
    return SavedFile{fs::u8path(path), readStamp(in)};
}

// 將完整任務轉成版本 2 的文字，包含設定、tasks、原稿、寫入中紀錄與 END。
std::string serialize(const SavedState& state) {
    std::ostringstream out;
    out << "WEBSITE_DOWNLOADER_STATE 2\n" << std::quoted(state.url) << ' ' << state.maxDepth << ' '
        << state.allowExternal << ' ' << std::setprecision(17) << state.elapsed << ' ' << state.totalReceived << ' ' << state.restarting << '\n'
        << state.maxThreads << ' ' << std::quoted(state.fileType) << ' '
        << state.minSize.has_value() << ' ' << state.minSize.value_or(0) << ' '
        << state.maxSize.has_value() << ' ' << state.maxSize.value_or(0) << '\n'
        << state.tasks.size() << '\n';
    for (const auto& entry : state.tasks) {
        const auto& task = entry.second;
        out << std::quoted(task.url) << ' ' << static_cast<int>(task.status) << ' ' << task.depth << ' '
            << task.storedDepth << ' ' << task.originalDepth << ' ' << task.moveDepth << ' ' << task.received << '\n'
            << std::quoted(task.aliasOf) << ' ' << std::quoted(task.error) << '\n'
            << task.response.statusCode << ' ' << std::quoted(task.response.finalUrl) << ' '
            << std::quoted(task.response.contentType) << ' ' << task.response.contentLength.has_value() << ' '
            << task.response.contentLength.value_or(0) << '\n' << std::quoted(task.source) << '\n'
            << task.aliases.size();
        for (const auto& alias : task.aliases) out << ' ' << std::quoted(alias);
        out << '\n';
        writeFile(out, task.file); writeFile(out, task.original);
        out << task.writing.has_value() << '\n';
        if (task.writing) {
            writeFile(out, task.writing->part);
            out << std::quoted(task.writing->target.generic_u8string()) << ' '
                << static_cast<int>(task.writing->kind) << ' ' << task.writing->ready << '\n';
        }
    }
    out << "DIRECTORY " << std::quoted(state.outputDirectory) << "\nEND\n";
    return out.str();
}

// 解析版本 1／2，檢查數量、狀態、深度、設定範圍與結尾；版本 1 預設單 worker、無篩選。
SavedState deserialize(const std::string& text) {
    std::istringstream in(text);
    std::string magic; int version = 0, external = 0, restarting = 0;
    SavedState state;
    std::size_t count = 0;
    if (!(in >> magic >> version) || magic != "WEBSITE_DOWNLOADER_STATE" || (version != 1 && version != 2))
        throw StateError("Unsupported or damaged download state.");
    if (!(in >> std::quoted(state.url) >> state.maxDepth >> external >> state.elapsed >> state.totalReceived >> restarting) ||
        state.maxDepth < 0 || (external != 0 && external != 1) || !std::isfinite(state.elapsed) || state.elapsed < 0)
        throw StateError("Invalid config/statistics in state.");
    if (version == 2) {
        int minimum = 0, maximum = 0; std::uint64_t low = 0, high = 0;
        if (!(in >> state.maxThreads >> std::quoted(state.fileType) >> minimum >> low >> maximum >> high) ||
            state.maxThreads < 1 || (minimum != 0 && minimum != 1) || (maximum != 0 && maximum != 1))
            throw StateError("Invalid filter/thread settings in state.");
        if (state.fileType.size() > 32) throw StateError("Invalid file type in state.");
        for (unsigned char c : state.fileType) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
            throw StateError("Invalid file type in state.");
        if (minimum) state.minSize = low;
        if (maximum) state.maxSize = high;
        if (minimum && maximum && low >= high) throw StateError("Invalid size range in state.");
    }
    if (!(in >> count) || count > 1000000) throw StateError("Invalid task count in state.");
    state.allowExternal = external != 0;
    if (restarting != 0 && restarting != 1) throw StateError("Invalid restart marker.");
    state.restarting = restarting != 0;
    for (std::size_t i = 0; i < count; ++i) {
        SavedTask task; int status = 0, lengthPresent = 0, writing = 0;
        std::uint64_t length = 0; std::size_t aliases = 0;
        if (!(in >> std::quoted(task.url) >> status >> task.depth >> task.storedDepth >> task.originalDepth
              >> task.moveDepth >> task.received >> std::quoted(task.aliasOf) >> std::quoted(task.error)
              >> task.response.statusCode >> std::quoted(task.response.finalUrl) >> std::quoted(task.response.contentType)
              >> lengthPresent >> length >> std::quoted(task.source) >> aliases) || status < 0 || status > (version == 1 ? 5 : 6) ||
            aliases > 1000000 || (lengthPresent != 0 && lengthPresent != 1) || task.depth < 0 || task.depth > state.maxDepth ||
            task.storedDepth < 0 || task.storedDepth > state.maxDepth || task.originalDepth < 0 || task.originalDepth > state.maxDepth ||
            task.moveDepth < -1 || task.moveDepth > state.maxDepth)
            throw StateError("Invalid task record in state.");
        task.status = static_cast<SavedStatus>(status);
        if (lengthPresent) task.response.contentLength = length;
        for (std::size_t n = 0; n < aliases; ++n) {
            std::string alias;
            if (!(in >> std::quoted(alias))) throw StateError("Invalid redirect aliases in state.");
            task.aliases.push_back(alias);
        }
        task.file = readFile(in); task.original = readFile(in);
        if (!(in >> writing) || (writing != 0 && writing != 1)) throw StateError("Invalid pending write record.");
        if (writing) {
            SavedWrite pending;
            auto part = readFile(in);
            std::string target; int kind = 0, ready = 0;
            if (!part || !(in >> std::quoted(target) >> kind >> ready) || kind < 0 || kind > 2 || (ready != 0 && ready != 1))
                throw StateError("Invalid pending write metadata.");
            pending.part = *part; pending.target = fs::u8path(target);
            pending.kind = static_cast<WriteKind>(kind); pending.ready = ready != 0;
            task.writing = pending;
        }
        if (!state.tasks.emplace(task.url, std::move(task)).second) throw StateError("Duplicate URL in state.");
    }
    if (!(in >> magic)) throw StateError("Truncated state file.");
    if (magic == "DIRECTORY") {
        if (!(in >> std::quoted(state.outputDirectory) >> magic)) throw StateError("Invalid output directory metadata.");
    }
    if (magic != "END") throw StateError("Truncated state file.");
    in >> std::ws;
    if (!in.eof()) throw StateError("Unexpected data after state.");
    return state;
}
} // namespace

// 將實際檔案轉為相對根目錄的 SavedFile，不自行寫 state。
SavedFile TaskSession::record(const fs::path& path, const FileStamp& stamp) const {
    return {fs::absolute(path).lexically_normal().lexically_relative(files.root()), stamp};
}

// 驗證根 URL、alias 關係、最小／存放深度對應的預期路徑、正式檔與 pending write 是否一致。
void TaskSession::validatePaths(const Config& config) const {
    if (parseURL(state.url).str() != state.url || !state.tasks.count(state.url))
        throw StateError("Invalid origin URL or missing root task in state.");
    // 從 URL、深度及檔案角色重算合法路徑，避免直接信任狀態檔提供的保存位置。
    auto expected = [&](const SavedTask& task, int depth, StoredFile role) {
        return storedPath(downloadDirectory(config, depth), parseURL(task.response.finalUrl), task.response.contentType, role)
            .lexically_relative(files.root());
    };
    for (const auto& entry : state.tasks) {
        const auto& task = entry.second;
        if (task.status != SavedStatus::Skipped && parseURL(task.url).str() != task.url)
            throw StateError("Non-canonical URL in state.");
        if (task.status == SavedStatus::Alias && (!state.tasks.count(task.aliasOf) || task.aliasOf == task.url))
            throw StateError("Invalid alias target in state.");
        if (task.status == SavedStatus::Alias) {
            std::set<std::string> seen;
            auto link = &task;
            while (link->status == SavedStatus::Alias) {
                if (!seen.insert(link->url).second || !state.tasks.count(link->aliasOf))
                    throw StateError("Alias cycle in state.");
                link = &state.tasks.at(link->aliasOf);
            }
        }
        if (task.file && (task.response.statusCode < 200 || task.response.statusCode >= 300 || task.response.statusCode == 206))
            throw StateError("Invalid status for a saved complete file.");
        for (const auto& alias : task.aliases)
            if (parseURL(alias).str() != alias) throw StateError("Invalid redirect URL in state.");
        if (task.file && task.file->path != expected(task, task.storedDepth, StoredFile::Content))
            throw StateError("Saved file path does not match its URL/depth.");
        if (task.original && task.original->path != expected(task, task.originalDepth, StoredFile::Original))
            throw StateError("Original path does not match its URL/depth.");
        if (task.writing) {
            auto role = task.writing->kind == WriteKind::Original ? StoredFile::Original : StoredFile::Content;
            int depth = role == StoredFile::Original ? task.originalDepth : task.storedDepth;
            auto target = expected(task, depth, role);
            auto part = target; part += L".part";
            if (task.writing->target != target || task.writing->part.path != part)
                throw StateError("Unsafe or inconsistent pending write path.");
        }
        if (task.status == SavedStatus::Completed && !task.file)
            throw StateError("Completed task has no file record.");
        if (task.status == SavedStatus::Explored && (task.file || task.original || task.writing ||
            task.response.statusCode < 200 || task.response.statusCode >= 300 || task.response.statusCode == 206))
            throw StateError("Invalid filtered task record.");
        if ((task.status == SavedStatus::Completed || task.status == SavedStatus::Explored) &&
            parseURL(task.response.finalUrl).str() != task.response.finalUrl)
            throw StateError("Invalid final URL in state.");
    }
}

// 處理 rename 已發生但 state 還沒更新的情況，驗證並清理登記的 .part，恢復搬移位置。
void TaskSession::recoverWrites() {
    for (auto& entry : state.tasks) {
        auto& task = entry.second;
        if (task.writing) {
            auto& write = *task.writing;
            auto target = files.inspect(write.target);
            if (write.ready && target && sameFile(*target, write.part.stamp)) {
                SavedFile finished{write.target, *target};
                if (write.kind == WriteKind::Original) task.original = finished;
                else { task.file = finished; task.status = SavedStatus::Completed; }
            }
            files.remove(write.part.path, write.part.stamp, false);
            task.writing.reset();
        }
        if (task.moveDepth >= 0 && task.file) {
            Config location; location.outputDir = files.root();
            auto path = storedPath(downloadDirectory(location, task.moveDepth), parseURL(task.response.finalUrl),
                                   task.response.contentType).lexically_relative(files.root());
            auto old = files.inspect(task.file->path);
            auto moved = files.inspect(path);
            if (!old && moved && sameFile(*moved, task.file->stamp)) {
                task.file->path = path; task.storedDepth = task.moveDepth;
            }
            task.moveDepth = -1;
        }
    }
}

// 先驗證所有管理檔，再呼叫 beforeDelete 保存意圖，最後只刪除本任務記錄的產物。
void TaskSession::clearDownloads(const std::function<void()>& beforeDelete) {
    // 先完整驗證，再開始刪除；未知檔、被替換的檔案與 reparse point 不會被刪除。
    for (const auto& entry : state.tasks) {
        for (const auto* record : {&entry.second.file, &entry.second.original}) if (*record) {
            auto actual = files.inspect((*record)->path);
            if (actual && !sameFile(*actual, (*record)->stamp))
                throw StateError("Managed file changed; restart will not delete it: " + (*record)->path.u8string());
        }
    }
    beforeDelete(); // 所有檔案驗證通過後，先落盤 Restart 意圖，再清理。
    for (const auto& entry : state.tasks)
        for (const auto* record : {&entry.second.file, &entry.second.original}) if (*record)
            files.remove((*record)->path, (*record)->stamp);
}

// 取得輸出鎖，讀舊任務、確認 URL／參數、處理 Resume／Restart 或建立新入口工作，最後存檔。未指定模式時可呼叫 ask callback。
TaskSession::TaskSession(Config& config, const std::function<RunMode()>& ask) : files(config.outputDir) {
    try {
        if (files.exists()) {
            state = deserialize(files.read());
            if (state.url != config.url) throw StateError("This output contains a different URL task; choose its original URL or a new output directory.");
            Config saved = config; saved.maxDepth = state.maxDepth; saved.allowExternal = state.allowExternal;
            validatePaths(saved);
            if (state.restarting) config.mode = RunMode::Restart;
            else if (config.mode == RunMode::Ask) config.mode = ask();
            if (!config.depthProvided) config.maxDepth = state.maxDepth;
            if (!config.externalProvided) config.allowExternal = state.allowExternal;
            if (!config.threadsProvided) config.maxThreads = state.maxThreads;
            if (!config.typeProvided) config.fileType = state.fileType;
            if (!config.minProvided) config.minSize = state.minSize;
            if (!config.maxProvided) config.maxSize = state.maxSize;
            if (config.maxDepth != state.maxDepth || config.allowExternal != state.allowExternal ||
                config.maxThreads != state.maxThreads || config.fileType != state.fileType ||
                config.minSize != state.minSize || config.maxSize != state.maxSize)
                throw StateError("Parameters differ from the saved task; use its original settings or a new output directory.");
            recoverWrites();
            if (config.mode == RunMode::Resume) {
                for (auto& entry : state.tasks) {
                    auto& task = entry.second;
                    for (auto* record : {&task.file, &task.original}) if (*record) {
                        auto actual = files.inspect((*record)->path);
                        if (actual && !sameFile(*actual, (*record)->stamp))
                            throw StateError("Saved file changed; refusing to overwrite: " + (*record)->path.u8string());
                        if (!actual) record->reset();
                    }
                    if (task.status == SavedStatus::Completed && !task.file) task.status = SavedStatus::Pending;
                    if (task.status == SavedStatus::Failed || task.status == SavedStatus::Running) task.status = SavedStatus::Pending;
                }
                resumed = true;
            } else if (config.mode == RunMode::Restart) {
                // 清理前的 callback：先保存 Restart 意圖，讓中途終止後可接續同一次清理。
                clearDownloads([&] {
                    state.restarting = true;
                    save(state.elapsed, state.totalReceived);
                });
                state = SavedState{};
            } else throw StateError("Choose resume or restart.");
        } else if (config.mode != RunMode::Ask) {
            throw StateError("No saved task exists. Older downloads without a manifest cannot be resumed/restarted; use a new output directory.");
        }
        if (!resumed) {
            state.url = config.url; state.maxDepth = config.maxDepth; state.allowExternal = config.allowExternal;
            state.maxThreads = config.maxThreads; state.fileType = config.fileType;
            state.minSize = config.minSize; state.maxSize = config.maxSize;
            SavedTask root; root.url = config.url;
            state.tasks.emplace(root.url, std::move(root));
        }
        save(state.elapsed, state.totalReceived);
    } catch (const StateError&) { throw; }
    catch (const std::exception& error) { throw StateError(error.what()); }
}

// 更新根目錄 metadata、累積時間與接收量，serialize 後交給 StateFile::write；失敗轉成 StateError。
void TaskSession::save(double elapsed, std::uint64_t totalReceived) {
    state.outputDirectory = files.root().generic_u8string();
    state.elapsed = elapsed; state.totalReceived = totalReceived;
    try { files.write(serialize(state)); }
    catch (const std::exception& error) { throw StateError("Cannot checkpoint task: " + std::string(error.what())); }
}
