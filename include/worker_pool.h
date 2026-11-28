#pragma once
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class WorkerPool {
public:
    explicit WorkerPool(int count);
    ~WorkerPool();
    void submit(std::function<void()> job);
    void waitIdle();
private:
    void worker();
    std::mutex mutex;
    std::condition_variable ready, idle;
    std::deque<std::function<void()>> jobs;
    std::vector<std::thread> threads;
    std::size_t active = 0;
    bool stopping = false;
    std::exception_ptr error;
};
