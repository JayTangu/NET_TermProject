#include "worker_pool.h"
#include <stdexcept>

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
WorkerPool::~WorkerPool() {
    { std::lock_guard<std::mutex> lock(mutex); stopping = true; }
    ready.notify_all();
    for (auto& thread : threads) thread.join();
}
void WorkerPool::submit(std::function<void()> job) {
    { std::lock_guard<std::mutex> lock(mutex); jobs.push_back(std::move(job)); }
    ready.notify_one();
}
void WorkerPool::waitIdle() {
    std::unique_lock<std::mutex> lock(mutex);
    idle.wait(lock, [&] { return jobs.empty() && active == 0; });
    if (error) std::rethrow_exception(error);
}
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
