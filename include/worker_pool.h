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
    // 建立固定數量 worker；若建立途中失敗，先喚醒並等待已建立的執行緒，再回報錯誤。
    explicit WorkerPool(int count);
    // 發布停止並喚醒 worker，等待已提交工作與所有 worker 結束後釋放工作池。
    ~WorkerPool();
    // 加鎖將 callable 放入 jobs，解鎖後喚醒一個 worker。
    void submit(std::function<void()> job);
    // 等到 jobs 為空且 active 為 0；若 pool 捕捉到未處理例外，將其重新丟回呼叫端。
    void waitIdle();
private:
    // 等工作，取出後 active++，解鎖執行 job；完成後 active--，必要時通知 idle。未處理例外會記錄並清除待派工作。
    void worker();
    std::mutex mutex;
    std::condition_variable ready, idle;
    std::deque<std::function<void()>> jobs;
    std::vector<std::thread> threads;
    std::size_t active = 0;
    bool stopping = false;
    std::exception_ptr error;
};
