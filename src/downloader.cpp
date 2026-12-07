#include "downloader.h"
#include "http.h"
#include "parser.h"
#include "progress.h"
#include "storage.h"
#include "state.h"
#include "filter.h"
#include "worker_pool.h"
#include <mutex>
#include <deque>
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <set>

namespace {
struct DownloadedObject {
    ResponseMeta response;
    std::unique_ptr<FileDownload> file;
    std::string source;
    ParsedDocument document;
    std::string progressURL;
    int minDepth = std::numeric_limits<int>::max();
    int storedDepth = 0;
    int expandedDepth = -1; // 尚未展開；-1 不會與合法的最大深度值混淆。
};

// redirect 指向已完成物件時，callback 中止新的 request，直接共用其 mapping。
struct ReuseDownload { std::size_t index; };
struct DeferDownload { std::string target; };
struct FilteredDownload {};
struct Reservation { std::string owner, claimant; };
struct Deferred { std::string requested; std::vector<std::string> aliases; int depth; };
} // namespace

// 重建既有結果、派發工作、等待全部探索完成、整理深度、離線改寫，最後彙整結果。
DownloadResult startDownload(const Config& config, std::atomic<bool>& stop, Progress& progress, TaskSession& session) {
    DownloadResult result;
    Url initial = parseURL(config.url);
    if (config.maxDepth < 0) throw std::runtime_error("Depth cannot be negative.");
    auto& saved = session.state;
    const auto previousReceived = saved.totalReceived;
    // 深度優先順序為 0,1,2...；同一層使用 FIFO，資源可繼續加入當前層。
    std::map<int, std::deque<std::string>> pending;
    std::map<std::string, int> depths;
    std::set<std::string> failed, excluded;
    std::map<std::string, std::size_t> completed;
    std::vector<DownloadedObject> objects;
    // 保護佇列、URL 關係、狀態與累計數，不跨網路 I/O 持有鎖。
    std::mutex managerMutex;
    std::map<std::string, Reservation> reservations;
    std::map<std::string, std::vector<Deferred>> waiters;
    std::exception_ptr fatal;
    // 保存目前任務狀態、累積耗時與接收量；呼叫端須確保共用資料已同步。
    auto checkpoint = [&] { session.save(progress.snapshot().elapsed, previousReceived + result.receivedBytes); };

    // 正規化 URL 並檢查外站政策；首次發現或深度降低時加入對應層的待處理佇列。
    auto schedule = [&](const std::string& reference, int depth) {
        try {
            Url url = parseURL(reference);
            if (!config.allowExternal && url.host != initial.host) {
                if (excluded.insert(url.str()).second) {
                    result.skipped.push_back(url.str() + " (external host disabled)");
                    progress.skipped(url.str(), depth, "external host disabled");
                    auto& task = saved.tasks[url.str()]; task.url = url.str(); task.depth = depth;
                    task.status = SavedStatus::Skipped; task.error = "external host disabled";
                }
                return;
            }
            auto found = depths.find(url.str());
            if (found == depths.end() || depth < found->second) {
                depths[url.str()] = depth;
                pending[depth].push_back(url.str());
                progress.queued(url.str(), depth);
                auto& task = saved.tasks[url.str()]; task.url = url.str(); task.depth = depth;
            }
        } catch (const std::runtime_error& error) {
            if (excluded.insert(reference).second) {
                result.skipped.push_back(reference + " (" + error.what() + ")");
                progress.skipped(reference, depth, error.what());
                auto& task = saved.tasks[reference]; task.url = reference; task.depth = depth;
                task.status = SavedStatus::Skipped; task.error = error.what();
            }
        }
    };

    // 依物件最小深度展開已解析文件；資源同層，允許的導覽連結加一層，避免重複展開。
    auto expand = [&](std::size_t index, int depth) {
        auto& object = objects[index];
        object.minDepth = std::min(object.minDepth, depth);
        saved.tasks.at(object.progressURL).depth = object.minDepth;
        progress.queued(object.progressURL, object.minDepth);
        if (object.expandedDepth >= 0 && object.minDepth >= object.expandedDepth) return;
        object.expandedDepth = object.minDepth;
        for (const auto& reference : resourceURLs(object.document)) schedule(reference, object.minDepth);
        if (object.minDepth < config.maxDepth)
            for (const auto& reference : pageURLs(object.document)) schedule(reference, object.minDepth + 1);
    };

    // 將 redirect 別名指向同一物件，更新最小深度與持久化關係，再展開必要連結。
    auto recordAliases = [&](std::size_t index, const std::vector<std::string>& aliases, int depth) {
        int minimum = depth;
        for (const auto& alias : aliases) {
            auto known = depths.find(alias);
            if (known != depths.end()) minimum = std::min(minimum, known->second);
        }
        for (const auto& alias : aliases) {
            completed[alias] = index;
            progress.reused(alias, objects[index].progressURL);
            auto known = depths.find(alias);
            if (known == depths.end() || minimum < known->second) depths[alias] = minimum;
            auto& primary = saved.tasks.at(objects[index].progressURL);
            if (std::find(primary.aliases.begin(), primary.aliases.end(), alias) == primary.aliases.end()) primary.aliases.push_back(alias);
            if (alias != primary.url) {
                auto& task = saved.tasks[alias]; task.url = alias; task.depth = minimum;
                task.status = SavedStatus::Alias; task.aliasOf = primary.url;
            }
        }
        expand(index, minimum); // 必要時從保留的 parsed document 重新展開，不再下載。
    };

    try {
    // 由 manifest 重建已完成物件與佇列；HTML/CSS 使用保存的原稿重新解析。
    for (auto& entry : saved.tasks) {
        auto& task = entry.second;
        depths[task.url] = task.depth;
        progress.queued(task.url, task.depth);
        if (task.status == SavedStatus::Skipped) {
            excluded.insert(task.url);
            result.skipped.push_back(task.url + " (" + task.error + ")");
            progress.skipped(task.url, task.depth, task.error);
            continue;
        }
        if (task.status != SavedStatus::Completed && task.status != SavedStatus::Explored) continue;
        DownloadedObject object;
        object.progressURL = task.url; object.response = task.response;
        object.source = task.source; object.storedDepth = task.storedDepth;
        if (task.file) object.file = FileDownload::restore(downloadDirectory(config, task.storedDepth), parseURL(task.response.finalUrl),
                                             task.response.contentType, task.file->stamp);
        object.document = extractLinks(object.source, documentKind(task.response.contentType, parseURL(task.response.finalUrl)),
                                        parseURL(task.response.finalUrl));
        if (object.file) progress.restored(task.url, task.response, object.file->path(), task.received, object.file->bytes());
        else {
            progress.headers(task.url, task.response);
            progress.filtered(task.url, task.error, true, task.received);
            result.skipped.push_back(task.url + " (" + task.error + ")");
        }
        std::size_t index = objects.size();
        completed[task.url] = index;
        for (const auto& alias : task.aliases) completed[alias] = index;
        objects.push_back(std::move(object));
    }
    for (auto& entry : saved.tasks) {
        auto& task = entry.second;
        auto known = completed.find(task.url);
        if (known != completed.end()) progress.reused(task.url, objects[known->second].progressURL);
        else if (task.status != SavedStatus::Skipped) pending[task.depth].push_back(task.url);
    }
    for (std::size_t i = 0; i < objects.size(); ++i) expand(i, saved.tasks.at(objects[i].progressURL).depth);
    checkpoint();

    // 釋放指定 owner 持有的全部 URL 處理權，讓其他工作不再等待此 owner。
    auto release = [&](const std::string& owner) {
        for (auto it = reservations.begin(); it != reservations.end(); ) {
            if (it->second.owner == owner) it = reservations.erase(it); else ++it;
        }
    };
    // 完成主工作與等待者的別名對照，處理連結展開後釋放 URL 處理權。
    auto finishAliases = [&](const std::string& owner, std::size_t index,
                             std::vector<std::string> aliases, int depth) {
        aliases.push_back(owner);
        recordAliases(index, aliases, depth);
        auto found = waiters.find(owner);
        if (found != waiters.end()) {
            for (auto& waiting : found->second) {
                waiting.aliases.push_back(waiting.requested);
                recordAliases(index, waiting.aliases, waiting.depth);
            }
            waiters.erase(found);
        }
        release(owner);
    };
    // 將 owner、redirect 前段及等待者標為失敗並釋放處理權；影響入口時中止任務。
    auto failOwner = [&](const std::string& owner, const std::vector<std::string>& aliases,
                         const std::string& reason) {
        std::set<std::string> affected{owner};
        affected.insert(aliases.begin(), aliases.end());
        for (const auto& claim : reservations) if (claim.second.owner == owner) affected.insert(claim.first);
        auto found = waiters.find(owner);
        if (found != waiters.end()) {
            for (const auto& waiting : found->second) {
                affected.insert(waiting.requested);
                affected.insert(waiting.aliases.begin(), waiting.aliases.end());
            }
            waiters.erase(found);
        }
        for (const auto& url : affected) {
            failed.insert(url);
            auto task = saved.tasks.find(url);
            if (task != saved.tasks.end()) {
                task->second.status = SavedStatus::Failed; task->second.error = reason;
                progress.failed(url, reason);
            }
        }
        release(owner);
        result.errors.push_back(owner + ": " + reason);
        if (affected.count(initial.str())) throw std::runtime_error(reason);
    };

    // 執行單一 URL 的下載工作，透過 HTTP callbacks 篩選、寫檔、更新狀態及協調 redirect。
    auto download = [&](const std::string& requested, int depth) {
        DownloadedObject object;
        object.progressURL = requested; object.storedDepth = depth;
        std::vector<std::string> traversed;
        DocumentKind kind = DocumentKind::Binary;
        std::string filterReason;
        std::uint64_t received = 0;
        // 釋放尚未發布的下載暫存，並在管理鎖內移除對應的寫入中紀錄。
        auto discard = [&] {
            object.file.reset();
            std::lock_guard<std::mutex> lock(managerMutex);
            saved.tasks.at(requested).writing.reset();
        };
        // 解析文件原稿；符合條件則發布正式檔，否則記錄篩除結果，再完成別名與新工作排程。
        auto saveObject = [&] {
            object.document = extractLinks(object.source, kind, parseURL(object.response.finalUrl));
            std::lock_guard<std::mutex> lock(managerMutex);
            checkCancelled(stop);
            auto& task = saved.tasks.at(requested);
            task.source = object.source; task.response = object.response;
            if (object.file) {
                task.writing->ready = true; task.writing->part.stamp = object.file->stamp();
                checkpoint();
                object.file->commit();
                task.file = session.record(object.file->path(), object.file->stamp());
                task.writing.reset(); task.status = SavedStatus::Completed;
                progress.completed(requested, object.file->bytes());
            } else {
                // 已探索但不保存；原始 HTML/CSS 留在狀態檔，Resume 不重抓。
                task.status = SavedStatus::Explored; task.error = filterReason;
                task.writing.reset(); task.file.reset();
                progress.filtered(requested, filterReason);
                result.skipped.push_back(requested + " (" + filterReason + ")");
            }
            auto index = objects.size();
            objects.push_back(std::move(object));
            finishAliases(requested, index, traversed, depth);
            checkpoint();
        };
        try {
            {
                std::lock_guard<std::mutex> lock(managerMutex);
                checkCancelled(stop);
                if (depths.at(requested) != depth || failed.count(requested)) return;
                auto known = completed.find(requested);
                if (known != completed.end()) { expand(known->second, depth); return; }
                progress.begin(requested);
                auto& task = saved.tasks.at(requested);
                task.status = SavedStatus::Running; task.aliasOf.clear(); task.error.clear(); task.source.clear();
                task.aliases.clear(); task.received = 0; task.storedDepth = depth;
                checkpoint();
            }
            object.response = downloadHTTP(parseURL(requested), stop,
                // Header callback：記錄回應並套用篩選，建立符合條件的暫存檔；文件仍需保留探索機會。
                [&](const ResponseMeta& response) {
                    auto finalUrl = parseURL(response.finalUrl);
                    object.response = response;
                    kind = documentKind(response.contentType, finalUrl);
                    if (!matchesType(config, response, finalUrl)) filterReason = "excluded by file type";
                    else if (response.contentLength && !matchesSize(config, *response.contentLength)) filterReason = "excluded by size";
                    std::lock_guard<std::mutex> lock(managerMutex);
                    auto& task = saved.tasks.at(requested);
                    task.response = response; task.aliases = traversed;
                    progress.headers(requested, response);
                    if (!filterReason.empty() && kind == DocumentKind::Binary) throw FilteredDownload{};
                    if (filterReason.empty()) {
                        object.file = std::make_unique<FileDownload>(downloadDirectory(config, depth), finalUrl, response.contentType);
                        progress.setPath(requested, object.file->path());
                        auto part = object.file->path(); part += L".part";
                        task.writing = SavedWrite{session.record(part, object.file->stamp()),
                            object.file->path().lexically_relative(session.files.root()), WriteKind::Download, false};
                    }
                    checkpoint();
                },
                // Body callback：累加流量、保留文件原稿並串流寫檔；超上限時依文件種類決定是否繼續探索。
                [&](const char* data, std::size_t size) {
                    checkCancelled(stop);
                    received += size;
                    {
                        std::lock_guard<std::mutex> lock(managerMutex);
                        result.receivedBytes += size; saved.tasks.at(requested).received += size;
                        progress.received(requested, size);
                    }
                    if (kind != DocumentKind::Binary) object.source.append(data, size);
                    if (config.maxSize && received > *config.maxSize) {
                        if (filterReason.empty()) filterReason = "excluded by size";
                        discard();
                        if (kind == DocumentKind::Binary) throw FilteredDownload{};
                    }
                    if (object.file) object.file->write(data, size);
                },
                // Request callback：真正連線前查詢快取與 URL 處理權，避免 redirect 目標被重複下載。
                [&](const Url& next) {
                    std::lock_guard<std::mutex> lock(managerMutex);
                    checkCancelled(stop);
                    progress.redirect(requested, next.str());
                    auto found = completed.find(next.str());
                    if (found != completed.end()) throw ReuseDownload{found->second};
                    if (failed.count(next.str())) throw std::runtime_error("Previously failed URL: " + next.str());
                    auto claim = reservations.find(next.str());
                    if (claim != reservations.end()) {
                        if (claim->second.owner != requested) throw DeferDownload{next.str()};
                        if (claim->second.claimant != requested) throw std::runtime_error("Redirect cycle across workers.");
                    } else reservations.emplace(next.str(), Reservation{requested, requested});
                    traversed.push_back(next.str());
                }, config.allowExternal, initial.host);
            if (filterReason.empty() && !matchesSize(config, received)) { filterReason = "excluded by size"; discard(); }
            saveObject();
        } catch (const FilteredDownload&) {
            discard();
            saveObject();
        } catch (const ReuseDownload& reuse) {
            std::lock_guard<std::mutex> lock(managerMutex);
            finishAliases(requested, reuse.index, traversed, depth);
            checkpoint();
        } catch (const DeferDownload& defer) {
            std::lock_guard<std::mutex> lock(managerMutex);
            auto known = completed.find(defer.target);
            if (known != completed.end()) finishAliases(requested, known->second, traversed, depth);
            else if (failed.count(defer.target)) failOwner(requested, traversed, "Redirect target failed: " + defer.target);
            else {
                auto owner = reservations.at(defer.target).owner;
                // 兩個 worker 可能同時要求互相移交；重新檢查，避免等待自己。
                if (owner == requested) failOwner(requested, traversed, "Redirect cycle across workers.");
                else {
                    // 移交 redirect 前段與其等待者，worker 不阻塞等另一個 worker。
                    waiters[owner].push_back(Deferred{requested, traversed, depth});
                    auto waiting = waiters.find(requested);
                    if (waiting != waiters.end()) {
                        for (auto& item : waiting->second) waiters[owner].push_back(std::move(item));
                        waiters.erase(waiting);
                    }
                    for (auto& claim : reservations) if (claim.second.owner == requested) claim.second.owner = owner;
                    auto& task = saved.tasks.at(requested);
                    task.status = SavedStatus::Pending; task.aliasOf = owner;
                    progress.waiting(requested, owner);
                }
            }
            checkpoint();
        } catch (const Cancelled&) { throw; }
        catch (const StateError&) { throw; }
        catch (const std::exception& error) {
            std::lock_guard<std::mutex> lock(managerMutex);
            failOwner(requested, traversed, error.what());
            checkpoint();
        }
    };

    {
        WorkerPool workers(config.maxThreads);
        while (!pending.empty()) {
            checkCancelled(stop);
            // 同層工作與新發現的資源都結束後，才開始下一層，確保最小深度。
            auto layer = pending.begin();
            int depth = layer->first;
            auto batch = std::move(layer->second); pending.erase(layer);
            // 每個 job 複製自己的 URL 與深度；致命例外保存至 fatal，並要求其他 worker 停止。
            for (const auto& requested : batch) workers.submit([&, requested, depth] {
                try { download(requested, depth); }
                catch (const Cancelled&) { stop.store(true); }
                catch (...) {
                    std::lock_guard<std::mutex> lock(managerMutex);
                    if (!fatal) fatal = std::current_exception();
                    stop.store(true);
                }
            });
            workers.waitIdle();
            if (fatal) std::rethrow_exception(fatal);
            checkCancelled(stop);
        }
    }


    // 全部路徑確定後，將較淺的 alias 發現所影響的檔案移到最小深度，不重新下載。
    progress.phase("Placing files by depth");
    for (auto& object : objects) {
        checkCancelled(stop);
        if (!object.file || object.storedDepth == object.minDepth) continue;
        try {
            auto& task = saved.tasks.at(object.progressURL);
            task.moveDepth = object.minDepth;
            checkpoint();
            object.file->relocate(downloadDirectory(config, object.minDepth));
            object.storedDepth = object.minDepth;
            task.storedDepth = object.minDepth; task.moveDepth = -1;
            task.file = session.record(object.file->path(), object.file->stamp());
            progress.setPath(object.progressURL, object.file->path());
            checkpoint();
        } catch (const StateError&) { throw;
        } catch (const std::exception& error) {
            result.errors.push_back(object.response.finalUrl + " (depth placement): " + error.what());
            progress.failed(object.progressURL, "depth placement: " + std::string(error.what()));
        }
    }
    std::map<std::string, std::filesystem::path> mapping;
    for (const auto& alias : completed) if (objects[alias.second].file) mapping[alias.first] = objects[alias.second].file->path();

    // 按最終位置改寫跨層連結；失敗與排除的 URL 不會出現在 mapping。
    progress.phase("Rewriting links");
    for (auto& object : objects) {
        checkCancelled(stop);
        try {
            auto& task = saved.tasks.at(object.progressURL);
            if (!object.file || documentKind(object.response.contentType, parseURL(object.response.finalUrl)) == DocumentKind::Binary) continue;
            auto rewritten = rewriteLinks(object.source, object.document, object.file->path(), mapping);
            if (rewritten == session.files.readFile(task.file->path)) continue;
            // 保留網路原稿供未來 Resume 重新解析；不重複解析已改寫的相對連結。
            if (!task.original) {
                task.originalDepth = object.storedDepth;
                FileDownload original(downloadDirectory(config, object.storedDepth), parseURL(object.response.finalUrl), object.response.contentType, StoredFile::Original);
                auto part = original.path(); part += L".part";
                task.writing = SavedWrite{session.record(part, original.stamp()),
                    original.path().lexically_relative(session.files.root()), WriteKind::Original, false};
                checkpoint();
                original.write(object.source.data(), object.source.size());
                task.writing->ready = true; task.writing->part.stamp = original.stamp();
                checkpoint();
                original.commit();
                task.original = session.record(original.path(), original.stamp()); task.writing.reset();
                checkpoint();
            }
            checkCancelled(stop);
            // 改寫 checkpoint callback：發布前記錄暫存身分與 ready，讓下次能恢復中斷的改寫。
            object.file->rewrite(rewritten, [&](const FileStamp& stamp, bool ready) {
                auto part = object.file->path(); part += L".part";
                task.writing = SavedWrite{session.record(part, stamp), task.file->path, WriteKind::Rewrite, ready};
                checkpoint();
            });
            task.file = session.record(object.file->path(), object.file->stamp());
            task.writing.reset(); task.error.clear();
            progress.savedSize(object.progressURL, object.file->bytes());
            checkpoint();
        } catch (const Cancelled&) { throw; }
        catch (const StateError&) { throw; }
        catch (const std::exception& error) {
            result.errors.push_back(object.response.finalUrl + " (offline rewrite): " + error.what());
            progress.failed(object.progressURL, "offline rewrite: " + std::string(error.what()));
        }
    }

    result.response = objects.at(completed.at(initial.str())).response;
    auto& root = objects.at(completed.at(initial.str()));
    if (root.file) result.path = root.file->path();
    for (const auto& object : objects) if (object.file) { ++result.completedFiles; result.bytes += object.file->bytes(); }
    checkpoint();
    return result;
    } catch (const StateError&) { throw; }
    catch (...) { checkpoint(); throw; }
}
