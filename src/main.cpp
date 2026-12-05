// main 只負責啟動／結束協調；HTTP、檔案、解析與排程細節交由各模組實作。
#include "cli.h"
#include "downloader.h"
#include "http.h"
#include "progress.h"
#include "state.h"
// winsock2.h 放在 windows.h 前，避免舊版 Winsock 宣告造成衝突。
#include <winsock2.h>
#include <windows.h>
#include <chrono>
#include <iomanip>
#include <iostream>

namespace {
// 匿名 namespace 讓此旗標與 handler 只供本 .cpp 使用。
// Windows 的控制事件 handler 與下載 worker 可能在不同執行緒存取旗標，
// 所以使用 atomic，不能用普通 bool 取代。
std::atomic<bool> stopRequested{false};
// 編譯時確認 atomic<bool> 不需要內部鎖，讓 handler 設旗標的操作保持簡單。
static_assert(std::atomic<bool>::is_always_lock_free, "Console handler needs a lock-free stop flag.");

// 符合 Windows console handler 的介面：WINAPI 指定呼叫慣例，DWORD 是事件代碼。
BOOL WINAPI handleConsoleEvent(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        // handler 不執行檔案 I/O、鎖定或執行緒等待。
        stopRequested.store(true, std::memory_order_relaxed);
        // TRUE 表示本 handler 已接手這次事件，讓正常下載流程有機會安全退出。
        return TRUE;
    }
    // 其他控制事件不在此處處理，交給系統／其他 handler。
    return FALSE;
}
} // namespace

// Windows Unicode 入口：argc 包含程式本身，argv[0] 是程式名稱。
// wchar_t* 參數保留中文目錄，CLI 再依需要轉成 UTF-8 或 filesystem::path。
int wmain(int argc, wchar_t* argv[]) {
    try {
        // 程式輸出字串使用 UTF-8；設定 console 的解讀方式。
        // 命令列輸入的 Unicode 支援則來自 wmain，兩者用途不同。
        SetConsoleOutputCP(CP_UTF8);
        // help 不需要建立輸出目錄、取得任務鎖或初始化網路。
        // L"--help" 是寬字串常值，可與 argv 的 wchar_t 字串比較。
        if (argc == 2 && std::wstring(argv[1]) == L"--help") {
            showUsage();
            return 0;
        }
        // 1. 取得設定：無參數時進互動模式，否則解析命令列；無效值會丟出例外。
        Config config = parseArguments(argc, argv);
        // 2. 先準備任務狀態並鎖住輸出目錄，避免兩個程序同時修改同一任務。
        // 若有舊紀錄，TaskSession 負責驗證／恢復／重新下載前的清理。
        // askSavedTaskAction 傳的是函式，只有需要詢問時才由 TaskSession 呼叫。
        // 這一步也可能把未明確指定的 config 選項更新成舊任務設定。
        TaskSession session(config, askSavedTaskAction);
        // 3. 建構時 WSAStartup；離開作用域時解構並 WSACleanup。
        // startDownload 返回／丟出前會結束 worker，因此網路清理不會早於下載工作。
        WinsockSession winsock;
        // 4. 註冊 Ctrl+C／Ctrl+Break 處理函式。TRUE 表示加入此 handler。
        if (!SetConsoleCtrlHandler(handleConsoleEvent, TRUE))
            throw std::runtime_error("Cannot install console stop handler.");
        // 5. 從此處開始量測本次下載階段耗時；不包含前面的輸入與任務準備時間。
        // steady_clock 是單調時鐘，適合量測經過時間。
        auto start = std::chrono::steady_clock::now();
        std::cout << "Output directory: " << std::filesystem::absolute(downloadDirectory(config)).u8string() << '\n';
        // Progress 建構時啟動單一顯示執行緒，worker 只更新其受鎖保護的資料。
        // 載入舊 elapsed，讓 Resume 的任務累積時間可以延續。
        Progress progress(config, session.state.elapsed);
        // result 保存正常返回後的統計、入口路徑及錯誤／排除清單。
        DownloadResult result;
        try {
            // 6. 核心下載：探索、派發 worker、接收檔案、保存狀態及離線連結改寫。
            // stopRequested 以參考交入，下載流程可觀察 handler 發布的停止要求。
            result = startDownload(config, stopRequested, progress, session);
            // 子物件失敗可能仍正常返回結果；要看 errors 才知道是否全部成功。
            // finish 會結束並等待顯示執行緒，之後 main 才印最終摘要，避免輸出交錯。
            progress.finish(result.errors.empty() ? "Completed" : "Completed with errors");
        } catch (const Cancelled&) {
            progress.finish("Cancelled");
            // 沒有指定物件的 throw; 代表重新丟出目前例外，交給最外層決定結束碼。
            throw;
        } catch (...) {
            // 其餘例外也先結束畫面；catch (...) 可接住非 std::exception 的例外。
            progress.finish("Failed");
            throw;
        }
        // 7. 下載已返回，worker 與顯示執行緒均已結束，彙整本次耗時與結果。
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        // JPG-only 等篩選可能排除入口 HTML，但其圖片仍成功保存。
        // 此時不能印出一個不存在的入口檔路徑。
        if (result.path.empty()) std::cout << "Entry object excluded by filters.\n";
        else std::cout << "Saved: " << result.path.u8string() << "\n";
        // HTTP 是入口物件的最終回應碼。
        // Completed files／Saved bytes：成功保存的網站物件數與目前容量，包含恢復的檔案。
        // Received bytes：本次 body 接收量，不重複計入 Resume 舊流量；可能包含失敗／篩除內容。
        // 兩種容量可能不同，因為離線改寫也可能改變 HTML／CSS 的正式檔大小。
        // errors 也包含離線改寫失敗；skipped 是排除結果，不當成成功或一般下載失敗。
        // Elapsed seconds 延續任務累積時間；This run seconds 只計這次下載階段。
        std::cout << "HTTP: " << result.response.statusCode << "\n"
                  << "Completed files: " << result.completedFiles << "\nSaved bytes: " << result.bytes << "\n"
                  << "Received bytes: " << result.receivedBytes << "\n"
                  << "Failed objects/rewrites: " << result.errors.size() << "\n"
                  << "Skipped objects: " << result.skipped.size() << "\n"
                  << "Elapsed seconds: " << std::fixed << std::setprecision(3) << progress.snapshot().elapsed << "\n"
                  << "This run seconds: " << elapsed << "\n";
        // 完整列出原因；一般結果送標準輸出，錯誤原因送標準錯誤輸出。
        for (const auto& skipped : result.skipped) std::cout << "Skipped: " << skipped << '\n';
        for (const auto& error : result.errors) std::cerr << "Error: " << error << '\n';
        // 結束碼 0：正常且無錯誤；1：至少有一項下載／改寫錯誤。
        return result.errors.empty() ? 0 : 1;
    } catch (const Cancelled& error) {
        // 必須先接住特定取消例外，因為它也繼承自 std::exception。
        // 取消前的工作紀錄與清理由下載管理層處理；此處只回報，結束碼為 2。
        std::cerr << error.what() << '\n';
        return 2;
    } catch (const std::exception& error) {
        // 參數、目錄、狀態或網路等錯誤都可能來到這裡；what() 提供錯誤說明。
        // 例外離開作用域時，已建立的 session／winsock／progress 物件會依 RAII 解構。
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}
