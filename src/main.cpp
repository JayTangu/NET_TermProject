#include "cli.h"
#include "downloader.h"
#include "http.h"
#include "progress.h"
#include "state.h"
#include <winsock2.h>
#include <windows.h>
#include <chrono>
#include <iomanip>
#include <iostream>

namespace {
std::atomic<bool> stopRequested{false};
static_assert(std::atomic<bool>::is_always_lock_free, "Console handler needs a lock-free stop flag.");

BOOL WINAPI handleConsoleEvent(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        // handler 不執行檔案 I/O、鎖定或執行緒等待。
        stopRequested.store(true, std::memory_order_relaxed);
        return TRUE;
    }
    return FALSE;
}
} // namespace

int wmain(int argc, wchar_t* argv[]) {
    try {
        SetConsoleOutputCP(CP_UTF8);
        if (argc == 2 && std::wstring(argv[1]) == L"--help") {
            showUsage();
            return 0;
        }
        Config config = parseArguments(argc, argv);
        TaskSession session(config, askSavedTaskAction);
        WinsockSession winsock;
        if (!SetConsoleCtrlHandler(handleConsoleEvent, TRUE))
            throw std::runtime_error("Cannot install console stop handler.");
        auto start = std::chrono::steady_clock::now();
        std::cout << "Output directory: " << std::filesystem::absolute(downloadDirectory(config)).u8string() << '\n';
        Progress progress(config, session.state.elapsed);
        DownloadResult result;
        try {
            result = startDownload(config, stopRequested, progress, session);
            progress.finish(result.errors.empty() ? "Completed" : "Completed with errors");
        } catch (const Cancelled&) {
            progress.finish("Cancelled");
            throw;
        } catch (...) {
            progress.finish("Failed");
            throw;
        }
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (result.path.empty()) std::cout << "Entry object excluded by filters.\n";
        else std::cout << "Saved: " << result.path.u8string() << "\n";
        std::cout << "HTTP: " << result.response.statusCode << "\n"
                  << "Completed files: " << result.completedFiles << "\nSaved bytes: " << result.bytes << "\n"
                  << "Received bytes: " << result.receivedBytes << "\n"
                  << "Failed objects/rewrites: " << result.errors.size() << "\n"
                  << "Skipped objects: " << result.skipped.size() << "\n"
                  << "Elapsed seconds: " << std::fixed << std::setprecision(3) << progress.snapshot().elapsed << "\n"
                  << "This run seconds: " << elapsed << "\n";
        for (const auto& skipped : result.skipped) std::cout << "Skipped: " << skipped << '\n';
        for (const auto& error : result.errors) std::cerr << "Error: " << error << '\n';
        return result.errors.empty() ? 0 : 1;
    } catch (const Cancelled& error) {
        std::cerr << error.what() << '\n';
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}
