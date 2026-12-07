#include "worker_pool.h"
#include <stdexcept>

// 建立固定數量 worker；若建立途中失敗，先喚醒並等待已建立的執行緒，再回報錯誤。
WorkerPool::WorkerPool(int count) {
    if (count < 1) throw std::runtime_error("Worker count must be positive.");
    try { for (int i = 0; i < count; ++i) threads.emplace_back(&WorkerPool::worker, this); }
    catch (...) {
        { std::lock_guard<std::mutex> lock(mutex); stopping = true; }
        ready.notify_all();
        for (auto& thread : threads) thread.join();
        throw;
    }
}
// 發布停止並喚醒 worker，等待已提交工作與所有 worker 結束後釋放工作池。
WorkerPool::~WorkerPool() {
    { std::lock_guard<std::mutex> lock(mutex); stopping = true; }
    ready.notify_all();
    for (auto& thread : threads) thread.join();
}
// 加鎖將 callable 放入 jobs，解鎖後喚醒一個 worker。
void WorkerPool::submit(std::function<void()> job) {
    { std::lock_guard<std::mutex> lock(mutex); jobs.push_back(std::move(job)); }
    ready.notify_one();
}
// 等到 jobs 為空且 active 為 0；若 pool 捕捉到未處理例外，將其重新丟回呼叫端。
void WorkerPool::waitIdle() {
    std::unique_lock<std::mutex> lock(mutex);
    idle.wait(lock, [&] { return jobs.empty() && active == 0; });
    if (error) std::rethrow_exception(error);
}
// 等工作，取出後 active++，解鎖執行 job；完成後 active--，必要時通知 idle。未處理例外會記錄並清除待派工作。
void WorkerPool::worker() {
    while (true) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(mutex);
            ready.wait(lock, [&] { return stopping || !jobs.empty(); });
            if (stopping && jobs.empty()) return;
            job = std::move(jobs.front()); jobs.pop_front(); ++active;
        }
        try { job(); }
        catch (...) {
            std::lock_guard<std::mutex> lock(mutex);
            if (!error) error = std::current_exception();
            jobs.clear();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            --active;
            if (jobs.empty() && active == 0) idle.notify_all();
        }
    }
}
