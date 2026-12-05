# Website Downloader 程式導讀

本文件依 2026-12-05 專案中的 `src/*.cpp` 與 `include/*.h` 撰寫，說明目前已實作的階段 1–6。目標是讓你可以邊讀文件、邊開原始碼，理解一次下載如何完成，以及為什麼需要這些模組。

操作指令與測試紀錄見 [README.md](README.md)；題目限制見 [PROJECT_REQUIREMENTS.md](PROJECT_REQUIREMENTS.md)。本文件是學習用導讀，沒有新增產品功能。

## 目錄

- [1. 先搞懂檔案與語法](#basics)
- [2. 每個模組的角色與標頭檔](#modules)
- [3. 實際閱讀順序](#reading)
- [4. 用一次下載串起所有模組](#trace)
- [5. common.h：共用設定與資料](#common)
- [6. main.cpp：程式入口](#main)
- [7. cli.cpp：使用者輸入](#cli)
- [8. http.cpp：TCP 與 HTTP](#http)
- [9. storage.cpp：本機檔案](#storage)
- [10. parser.cpp：URL、HTML、CSS 與連結改寫](#parser)
- [11. filter.cpp：類型與大小篩選](#filter)
- [12. worker_pool.cpp：工作佇列與執行緒](#worker-pool)
- [13. state.cpp：任務保存、Resume 與 Restart](#state)
- [14. progress.cpp：即時進度與統計](#progress)
- [15. downloader.cpp：把所有功能接起來](#downloader)
- [16. 停止、恢復與失敗時的完整流程](#recovery)
- [17. 常見 C++ 寫法與標準函式庫](#cpp)
- [18. 自我檢查與 Demo 問答](#review)

<a id="basics"></a>
## 1. 先搞懂檔案與語法

### 1.1 `.h` 和 `.cpp` 的分工

以 HTTP 模組為例：

```cpp
// include/http.h：告訴其他模組「可以呼叫這個函式」。
ResponseMeta downloadHTTP(/* 參數 */);

// src/http.cpp：實作如何連線、送出 GET、解析回應。
ResponseMeta downloadHTTP(/* 參數 */) {
    // 實際處理步驟
}
```

上面是簡化示意，完整參數請看標頭檔。讀 `.h` 可以先掌握資料與介面，再到 `.cpp` 追處理細節。

- `#include "storage.h"`：引用本專案自己的標頭檔。編譯參數 `-Iinclude` 讓編譯器找到它。
- `#include <string>`：引用 C++ 標準函式庫。
- `#include <winsock2.h>`、`<windows.h>`：引用 Windows／Winsock API 宣告。
- `#pragma once`：避免同一個標頭在一個編譯單元中被重複展開。
- `namespace { ... }`：讓裡面的 helper 只供目前 `.cpp` 使用。不同檔案中的 `lower()` 因此可以各自存在。
- `ClassName::function()`：屬於該類別的方法，例如 `FileDownload::write()`。
- `~ClassName()`：解構子，物件生命週期結束時清理資源。
- `= delete`：禁止某個操作；本專案常用來禁止複製擁有 socket、handle 或 thread 的物件。

`common.h` 有少量 `inline` 函式，直接寫在標頭；`main.cpp` 是入口，不需要另外建立 `main.h`。

### 1.2 本文件的「函式」與「API」

| 類別 | 例子 | 去哪裡找實作 |
|---|---|---|
| 本專案函式 | `downloadHTTP()`、`extractLinks()` | 本專案 `.cpp` |
| 類別方法 | `FileDownload::commit()` | 對應模組的 `.cpp` |
| 區域 lambda | `schedule`、`saveObject` | 所在函式裡，沒有另外的全域宣告 |
| Windows／Winsock API | `CreateFileW()`、`recv()` | 作業系統提供；專案透過標頭與連結使用 |
| C++ 標準函式庫 | `std::thread`、`std::map` | 編譯器的 C++ 函式庫 |

函式索引會列出自訂函式、類別方法與有名稱的流程 lambda；短小的字元轉換、排序與等待條件 lambda 則放在其所屬函式中解釋。重複使用的字串、容器操作集中於第 17 節。

<a id="modules"></a>
## 2. 每個模組的角色與標頭檔

| 實作檔 | 標頭檔與主要宣告 | 角色 |
|---|---|---|
| [main.cpp](src/main.cpp) | 無專用標頭 | 啟動、建立各物件、註冊停止事件、啟動下載、輸出最終結果。 |
| 無對應 `.cpp` | [common.h](include/common.h)：`Config`、`ResponseMeta`、`RunMode`、`Cancelled` | 各模組共用的設定、資料與取消工具。 |
| [cli.cpp](src/cli.cpp) | [cli.h](include/cli.h)：`parseArguments`、`showUsage`、`askSavedTaskAction` | 把命令列／互動輸入轉成設定，驗證參數。 |
| [downloader.cpp](src/downloader.cpp) | [downloader.h](include/downloader.h)：`DownloadResult`、`startDownload` | 管理 URL、深度、去重、下載流程、篩選、狀態與離線改寫。 |
| [http.cpp](src/http.cpp) | [http.h](include/http.h)：`WinsockSession`、`HeaderCallback`、`BodyCallback`、`downloadHTTP` | 自行處理 TCP 連線、HTTP Request 與 Response。 |
| [storage.cpp](src/storage.cpp) | [storage.h](include/storage.h)：`FileDownload`、`StateFile`、`FileStamp`、`StoredFile` | 安全計算路徑、寫入／發布／改寫／移動檔案，提供狀態檔 I/O。 |
| [parser.cpp](src/parser.cpp) | [parser.h](include/parser.h)：`Url`、`DocumentKind`、`LinkSyntax`、`LinkReference`、`SourceRange`、`EmbeddedContent`、`ParsedDocument` 與解析函式 | URL 拆解、HTML／CSS 連結提取、離線連結改寫。 |
| [filter.cpp](src/filter.cpp) | [filter.h](include/filter.h)：四個篩選相關函式 | 解析類型與大小條件，判斷物件是否符合。 |
| [worker_pool.cpp](src/worker_pool.cpp) | [worker_pool.h](include/worker_pool.h)：`WorkerPool` | 固定 N 個 worker，維護可執行工作的佇列及等待機制。 |
| [state.cpp](src/state.cpp) | [state.h](include/state.h)：`SavedStatus`、`WriteKind`、`SavedFile`、`SavedWrite`、`SavedTask`、`SavedState`、`StateError`、`TaskSession` | 解讀任務紀錄，處理恢復、參數比對與重新下載。 |
| [progress.cpp](src/progress.cpp) | [progress.h](include/progress.h)：`ObjectStatus`、`ObjectSnapshot`、`ProgressSnapshot`、`Progress` | thread-safe 進度資料、速度／ETA 計算、終端機更新。 |

需要記住的責任邊界：

- `http` 解析 HTTP header／body 邊界；`parser` 解析 body 裡的 HTML／CSS。
- `storage` 負責如何讀寫檔案；`state` 負責哪些任務資訊應保存、如何恢復與清理。
- `downloader` 決定要做哪些工作；`worker_pool` 安排執行緒執行提交的工作。
- `progress` 提供目前畫面的資料；`state` 提供下次重新啟動時需要的資料。

<a id="reading"></a>
## 3. 實際閱讀順序

閱讀順序可以和執行順序不同。第一遍先建立主線，再回來補錯誤處理與安全檢查。

### 第一遍：快速看懂一個檔案如何下載

| 順序 | 打開檔案／搜尋位置 | 這一步要能回答的問題 |
|---|---|---|
| 1 | `common.h` 的 `Config`、`ResponseMeta` | 使用者設定與伺服器回應各裝在哪裡？ |
| 2 | `main.cpp` 的 `wmain()` | 程式由誰啟動？哪些物件在開始下載前建立？ |
| 3 | `cli.h` → `cli.cpp::parseArguments()` | 輸入如何變成 `Config`？ |
| 4 | `downloader.h` → `downloader.cpp` 的 `download` lambda | 單一 URL 的工作由誰負責？先略過 alias 與 Resume 細節。 |
| 5 | 同一個 lambda 裡的 `downloadHTTP(...)` | 三個 callback 分別何時被呼叫？ |
| 6 | `http.h` → `http.cpp::downloadHTTP()`、`sendRequest()` | GET 長什麼樣？如何判斷回應結束？ |
| 7 | `storage.h` → `FileDownload::write()`、`commit()` | 收到的 bytes 如何變成正式檔案？ |
| 8 | `parser.h` → `extractLinks()`、`resourceURLs()`、`pageURLs()` | 一頁完成後，如何產生新的下載工作？ |

第一遍先不逐行看 `storage.cpp` 的路徑保護、`parser.cpp` 的 escape tokenizer，以及 `state.cpp` 的序列化格式。先確定能說出「輸入 → GET → body → `.part` → 正式檔 → 找新連結」。

### 第二遍：看懂整個網站如何下載

依序讀 `downloader.cpp` 的 `schedule` → `expand` → 建立 `WorkerPool` 的迴圈 → `saveObject` → `Placing files by depth` → `Rewriting links`。

接著讀：

1. `worker_pool.cpp`：`submit()` → `worker()` → `waitIdle()`，理解為何 N 個 worker 不會讓下載超過上限。
2. `filter.cpp`：類型與大小如何判斷；再回 `download` 裡找 HTML／CSS 被篩掉時的分支。
3. `parser.cpp::rewriteLinks()`：為何必須知道成功檔案的最終路徑後，才能改寫連結。

### 第三遍：停止、恢復、畫面及錯誤處理

1. `main.cpp::handleConsoleEvent()` → `common.h::checkCancelled()`。
2. `state.cpp::TaskSession()` → `recoverWrites()` → `save()` → `serialize()`／`deserialize()`。
3. `downloader.cpp` 的 `checkpoint`、各個 `catch`、`recordAliases`、`finishAliases`、`failOwner`。
4. `progress.cpp::snapshot()` → `showProgress()` → `finish()`。
5. 最後補讀 storage 安全路徑與 parser 的 tokenizer helper。

在 VS Code 可用 `Ctrl+P` 開檔、`Ctrl+F` 搜尋函式名稱、`Ctrl+Shift+O` 看目前檔案的符號。若 C++ 語言服務已設定，可用 `F12` 跳到定義。區域 lambda 直接搜尋 `auto schedule` 之類的文字最清楚。

<a id="trace"></a>
## 4. 用一次下載串起所有模組

以下使用教學用的假想網站 `http://example.test/chapter/index.html`，用來追流程，並非要求連線此網址。假設設定為深度 1、兩個 worker、不篩選，首頁內容為：

```html
<link rel="stylesheet" href="/style.css">
<img src="/logo.png">
<a href="/about.html">About</a>
```

`style.css` 又有 `url(/bg.jpg)`，而 `about.html` 也引用 `/logo.png`。

### 4.1 啟動與第一個工作

1. `wmain()` 呼叫 `parseArguments()`，取得 `Config`。
2. 建立 `TaskSession`；它先建立 `StateFile`、保護輸出目錄並取得任務鎖，再載入既有紀錄或建立入口 URL 工作。
3. 建立 `WinsockSession`，呼叫 `WSAStartup()`。
4. 註冊 Ctrl+C handler；建立 `Progress`，啟動顯示執行緒。
5. 呼叫 `startDownload()`，從狀態重建物件與待處理工作。新任務最初只有深度 0 的入口 URL。
6. 建立兩個 worker，將目前最淺深度的一批工作 `submit()` 進去。第一批只有首頁，所以只有一個 worker 有網路工作。

### 4.2 單一 HTTP 回應如何走到檔案

```text
worker 執行 downloader 的 download(URL, depth)
  → downloadHTTP()
      → beforeRequest(next URL)：檢查去重、保留此 URL 的處理權
      → connectServer()：DNS + TCP
      → sendRequest()：自行產生並送出 GET
      → readHeaders()：取得 HTTP metadata
      → onHeader(response)：判斷類型／大小，必要時建立 .part
      → Reader::exact() / readChunked() / Reader::toClose()
          → 每段 body 呼叫 onBody(data, size)
              → 更新接收量與畫面
              → HTML/CSS 保留原始文字
              → FileDownload::write() 寫入 .part
  → 回應完整後 saveObject()
      → extractLinks() 解析保留的原稿
      → 保存 ready 寫入紀錄
      → FileDownload::commit() 發布正式檔
      → 記錄成功路徑、alias 與進度
      → expand() 發現新工作
```

`onHeader`、`onBody` 是 `downloader.cpp` 傳給 HTTP 模組的 lambda。HTTP 模組在正確的時機呼叫它們，因此不用知道檔案要存哪裡，也不用直接依賴畫面或任務狀態。

### 4.3 深度與佇列的變化

| 時點 | 深度 0 的待處理工作 | 深度 1 的待處理工作 |
|---|---|---|
| 開始 | 首頁 | 無 |
| 首頁完成並展開 | `/style.css`、`/logo.png` | `/about.html` |
| CSS 完成並展開 | 新加入 `/bg.jpg`，以及尚未完成的同層工作 | `/about.html` |
| 深度 0 全部結束 | 無 | `/about.html` |
| about 完成 | 無；`/logo.png` 已在根層，無須重新排程 | 無新工作，或其他允許的同層資源 |

實際同批內的完成次序由網路速度決定。管理流程會等同批工作結束，再處理新加入的最淺層工作；所有深度 0 的工作結束後，才開始深度 1。

圖片與 CSS 維持引用頁的深度；`a`／`area` 超連結增加一層。因此 `--depth 0` 仍會下載首頁的圖片與 CSS。

### 4.4 最後才改寫離線連結

完成下載後，管理流程確認每個物件的最小深度並處理必要的移動，建立「URL → 成功保存的本機路徑」mapping，再呼叫 `rewriteLinks()`。

例如首頁的 `/about.html` 會改成本機 `depth_1` 內的相對路徑；about 的 `/logo.png` 會連回根層共用圖片。失敗、超出深度或篩掉的目標保留線上網址。

實際檔名會包含 `h_`、`d_`、`f_` 前綴與 URL 雜湊；不能直接用遠端的 `/logo.png` 猜本機完整檔名，必須查 mapping。

<a id="common"></a>
## 5. common.h：共用設定與資料

來源：[common.h](include/common.h)。

| 宣告 | 用途 |
|---|---|
| `RunMode` | `Ask` 表示需要時詢問；`Resume` 繼續；`Restart` 清理本任務產物後重抓。 |
| `Config` | 保存 URL、輸出目錄、深度、外站、同時下載上限、類型與大小條件。 |
| `depthProvided` 等 `*Provided` 欄位 | 區分「使用者明確輸入」與「未輸入」。Resume 時未輸入的設定可載入舊值，明確輸入的值則要比對。 |
| `ResponseMeta` | HTTP 狀態碼、Content-Type、可選的 Content-Length、最後 URL。沒有 Content-Length 時使用 `std::nullopt`。 |
| `Cancelled::Cancelled()` | 建立取消例外的說明文字；用例外讓深層下載流程返回外層清理。 |
| `downloadDirectory(config, depth)` | 深度 0 回傳輸出根目錄；其他深度回傳根目錄下的 `depth_N`。只計算路徑，不建立目錄。 |
| `checkCancelled(stop)` | 讀取 atomic 停止旗標；已要求停止就丟出 `Cancelled`。 |

`std::optional<uint64_t>` 能區分「沒有大小條件」與「大小條件是 0」；不能用數值 0 代替所有未設定情況。

<a id="main"></a>
## 6. main.cpp：程式入口

來源：[main.cpp](src/main.cpp)。

| 自訂函式 | 功能簡述 |
|---|---|
| `wmain(argc, argv)` | Windows Unicode 入口；處理 help，建立設定、任務、Winsock 與進度物件，呼叫下載，再輸出統計。正常完成回傳 0，失敗回傳 1，取消回傳 2。 |
| `handleConsoleEvent(event)` | 收到 Ctrl+C／Ctrl+Break 時，只將 `stopRequested` 設成 true，回傳已處理；其他事件不由此 handler 處理。 |

| 使用的 API／工具 | 在這裡做什麼 |
|---|---|
| `SetConsoleOutputCP(CP_UTF8)` | 設定 Windows console 輸出的 code page。 |
| `SetConsoleCtrlHandler()` | 註冊上述停止事件 callback。 |
| `std::atomic<bool>::store()` | 安全發布停止要求。handler 不執行存檔、鎖定或 join。 |
| `steady_clock::now()`、`duration<double>` | 量測本次執行耗時。 |
| `std::filesystem::absolute()`、路徑的 `u8string()` | 顯示絕對輸出目錄與 UTF-8 路徑。 |
| `static_assert` | 編譯時確認停止旗標是 lock-free；它是 C++ 語法，不是執行期函式。 |

物件宣告順序也有意義：`WinsockSession` 活得比下載 worker 久；`startDownload()` 返回前 worker 已結束，之後才會執行 `WSACleanup()`。

<a id="cli"></a>
## 7. cli.cpp：使用者輸入

來源：[cli.cpp](src/cli.cpp)、[cli.h](include/cli.h)。

| 自訂函式 | 功能簡述 |
|---|---|
| `readLine()` | 讀一行輸入。真正 console 用 UTF-16 `ReadConsoleW`；pipe／測試輸入用 UTF-8 `getline`，再轉為寬字串。去掉行尾 CR/LF。 |
| `utf8(wstring)` | 將 Windows 寬字串轉成程式使用的 UTF-8 字串。 |
| `parseDepth(text)` | 逐字解析非負整數，檢查 int 溢位。同時供深度與 worker 數字解析使用；worker 是否大於 0 由外層再檢查。 |
| `parseExternal(text)` | 不分大小寫解析 yes／no，其餘輸入報錯。 |
| `showUsage()` | 顯示支援選項、預設值、深度與篩選規則。 |
| `askSavedTaskAction()` | 詢問 resume 或 restart；無效回答不會自動選擇刪除。 |
| `parseArguments(argc, argv)` | 無參數進互動模式，否則讀命令列；檢查未知、重複、缺少值、互斥模式與大小範圍，正規化 URL，回傳 `Config`。 |

| Windows API | 功能簡述 |
|---|---|
| `GetStdHandle(STD_INPUT_HANDLE)` | 取得標準輸入 handle。 |
| `GetConsoleMode()` | 判斷輸入是否來自 Windows console。 |
| `ReadConsoleW()` | 從 console 讀取 Unicode 寬字元。 |
| `MultiByteToWideChar()` | 將 pipe 進來的 UTF-8 轉成 UTF-16；先查需要長度，再轉換。 |
| `WideCharToMultiByte()` | 將 UTF-16 輸入轉成 UTF-8，同樣分查長度與轉換兩次呼叫。 |

`parseArguments()` 的最終結果由兩種輸入模式共用，因此後續 downloader 不需要知道使用者從哪種模式輸入。

<a id="http"></a>
## 8. http.cpp：TCP 與 HTTP

來源：[http.cpp](src/http.cpp)、[http.h](include/http.h)。先讀公開的 `downloadHTTP()`，再沿它呼叫的 helper 往下追。

### 8.1 自訂函式與類別方法

| 函式／方法 | 功能簡述 |
|---|---|
| `WinsockSession::WinsockSession()` | 呼叫 `WSAStartup()` 初始化 Winsock 2.2。 |
| `WinsockSession::~WinsockSession()` | 以 `WSACleanup()` 清理 Winsock。 |
| `socketError(action)` | 將操作名稱與 `WSAGetLastError()` 組成例外。 |
| `Socket::Socket()` | 建立尚未持有有效 socket 的管理物件。 |
| `Socket::reset(next)` | 關閉舊 socket，改持有新 socket。 |
| `Socket::~Socket()` | 若有有效 socket，自動 `closesocket()`。 |
| `waitSocket(socket, writing, deadline, stop)` | 用 `select()` 等待可讀／可寫或錯誤，每次最多等待約 100ms，反覆檢查取消與截止時間。連線結果仍由呼叫端檢查。 |
| `connectServer(socket, url, stop)` | 解析 DNS、逐一嘗試位址、建立 nonblocking TCP socket、等待連線結果並讀取 `SO_ERROR`。 |
| `sendRequest(socket, url, stop)` | 自行產生 GET 與 CRLF；循環 `send()`，處理一次只送出部分資料。 |
| `Reader::Reader(socket, stop)` | 保存 socket 與停止旗標參考，準備 HTTP 接收緩衝區。 |
| `Reader::fill()` | 移除已消耗資料、等待 socket 可讀、`recv()` 補進 buffer；正常關閉回傳 false，錯誤丟例外。 |
| `Reader::line(limit)` | 從 buffer 找 CRLF；沒有完整行就繼續補資料，並檢查行長與截斷。 |
| `Reader::exact(size, sink)` | 精確交付指定數量 bytes 給 body callback；提前關閉視為截斷。 |
| `Reader::toClose(sink)` | 沒有已知長度時，持續交付資料直到正常連線關閉。 |
| `lower(value)` | 將 header 名稱等文字轉小寫。 |
| `trim(value)` | 去掉欄位值前後的空白與 tab。 |
| `isToken(c)` | 判斷字元能否出現在 HTTP 欄位名稱。 |
| `parseField(line)` | 將 `Name: value` 拆成名稱和值，驗證字元、名稱轉小寫。 |
| `number(value, base)` | 解析十進位 Content-Length 或十六進位 chunk size，檢查格式與溢位。 |
| `readHeaders(reader)` | 解析狀態行與 header，處理暫時性 1xx、大小上限、重複欄位與 framing 歧義。內部 `Headers` 保存解析結果。 |
| `readChunked(reader, sink)` | 解析每段 chunk size、body、CRLF，直到 0 chunk 與 trailer；只將真正內容交給 sink。 |
| `downloadHTTP(...)` | 統籌連線、GET、header、redirect 與 body framing，呼叫外層提供的 callback，回傳 `ResponseMeta`。 |

`HeaderCallback` 與 `BodyCallback` 是 `std::function` 型別別名，不是另外兩支 API 實作。第三個 `beforeRequest` callback 在每次真正連線前執行，用來讓 downloader 去重與協調 redirect。

### 8.2 Winsock API

| API／巨集 | 在本程式的用途 |
|---|---|
| `MAKEWORD(2, 2)` | 組成要傳給 WSAStartup 的版本值。它是巨集。 |
| `WSAStartup()`／`WSACleanup()` | 初始化／清理 Winsock 使用環境。 |
| `getaddrinfo()`／`freeaddrinfo()` | 取得 host／port 對應的可用網路位址，並釋放位址清單。 |
| `socket()` | 建立 TCP socket。 |
| `ioctlsocket(..., FIONBIO, ...)` | 設定 nonblocking 模式，避免 connect／recv 長時間卡住取消流程。 |
| `connect()` | 開始 TCP 連線；nonblocking 時常先回傳尚未完成。 |
| `select()` | 等待 socket 可讀、可寫或出現錯誤；在這裡搭配短等待與截止時間。 |
| `FD_ZERO()`／`FD_SET()` | 建立傳給 select 的 socket 集合，兩者是巨集。 |
| `getsockopt(..., SO_ERROR, ...)` | 確認非阻塞連線最後是否成功。可寫不保證成功。 |
| `send()` | 送出一部分 request bytes；必須依回傳長度繼續送。 |
| `recv()` | 接收一批 TCP bytes。正數為收到長度，0 為正常關閉，SOCKET_ERROR 表示錯誤。 |
| `closesocket()` | 關閉 socket；Windows socket 用此 API 清理。 |
| `WSAGetLastError()` | 取得 Winsock 錯誤代碼，包括可稍後重試的 `WSAEWOULDBLOCK`。 |

`SOCKET` 是 Windows socket 型別，`INVALID_SOCKET`／`SOCKET_ERROR` 是判斷值。`AF_UNSPEC` 讓 DNS 同時考慮支援的位址家族，`SOCK_STREAM`／`IPPROTO_TCP` 指定 TCP。

### 8.3 一次 request 與三種 body 結束方式

```http
GET /chapter/index.html HTTP/1.1
Host: example.test
Connection: close
Accept-Encoding: identity

```

實際每行結尾是 `\r\n`，最後還有一個空行。`identity` 要求不壓縮，因為本專案沒有實作 gzip 解壓縮。

| 回應條件 | 如何判斷內容完整 |
|---|---|
| `Content-Length: N` | `Reader::exact(N)` 精確讀 N bytes。 |
| `Transfer-Encoding: chunked` | `readChunked()` 依 chunk 格式讀取，驗證 0 chunk 與 trailer 結束。 |
| 兩者皆無，且允許有 body | `Reader::toClose()` 讀到正常 FIN。 |

HTTP header 和 body 可能在同一次 `recv()` 中一起到達，也可能一行被拆成多次接收。`Reader` 的 buffer 與 offset 保留未消耗資料，因此不能把「一次 recv」當成「一個 HTTP 回應」。

redirect 會重新解析 Location、檢查外站與循環，每個 HTTP 呼叫最多跟隨 10 次 redirect。HTTP 模組可透過 callback 提早停止不必下載的目標；這和「收到完整回應後才判定成功」是不同情況。

目前連線截止時間為 10 秒，送出／接收等待使用 15 秒；同步 `getaddrinfo()` 的 OS DNS 等待無法靠上述 socket timeout 控制。HTTPS／TLS、壓縮 body 與協定切換均未實作。

<a id="storage"></a>
## 9. storage.cpp：本機檔案

來源：[storage.cpp](src/storage.cpp)、[storage.h](include/storage.h)。這個模組使用 Windows 檔案 API；`storage.h` 是本專案自訂標頭。

### 9.1 先理解兩個主要類別

| 類別／資料 | 負責什麼 |
|---|---|
| `FileDownload` | 一份網站檔案的生命週期：建立 `.part` → 寫 bytes → commit → 必要時改寫或移動。 |
| `StateFile` | 狀態檔的安全讀寫、輸出目錄鎖、檔案檢查與驗證後刪除；它不解讀任務紀錄的文字格式。 |
| `FileStamp` | 檔案大小、FNV-1a 內容指紋、磁碟 volume 與 file index，供驗證使用。 |
| `StoredFile` | 區分網站正式內容 `Content` 與改寫前原稿 `Original`。 |
| `FileDownload::Impl`、`StateFile::Impl` | 隱藏實作細節的內部資料。標頭只保存 `unique_ptr<Impl>`，Windows handle 等細節留在 `.cpp`。 |

內容指紋用來核對檔案是否改變；本程式的 FNV-1a 不是加密用雜湊。測試紀錄另外提到的 SHA-256 比對是測試工具的工作。

### 9.2 路徑與檢查 helper

| 函式 | 功能簡述 |
|---|---|
| `fileError(action)` | 將動作與 `GetLastError()` 組成例外。 |
| `safeSegment(input)` | 將路徑片段編碼成 Windows 可用名稱；大寫、非法字元等以 `~HH` 表示，避免大小寫碰撞；過長則報錯。 |
| `urlId(url)` | 對正規化 URL 計算固定 FNV-1a 值，轉成十六進位字串，區分不同 query 等 URL。 |
| `relativePath(url, contentType)` | 建立 `h_host/d_directory/f_name~f識別碼.ext`；處理 index 名稱與 HTML／CSS 副檔名。 |
| `lockDirectory(handles, path, ancestorOnly)` | 檢查目錄、拒絕 reparse point，開啟目錄 handle、確認解析後位置，保留 handle 以限制目錄被搬移／刪除。輸出範圍外祖先有有限的 ACL 例外處理。 |
| `closeDirectories(handles)` | 反向關閉保留的目錄 handles。 |
| `protectDirectories(handles, root, parent, create)` | 沿磁碟根到父目錄逐層檢查／必要時建立目錄，並呼叫 `lockDirectory()`。 |
| `sameFile(a, b, checkContent)` | 比較 volume、file index；要求內容檢查時再比較大小與指紋。 |
| `storedPath(directory, url, type, role)` | 純粹計算正式檔或 `.download_sources/...original` 的絕對路徑。 |
| `handleStamp(handle, hashContent)` | 從 handle 取得檔案身分與大小；要求內容指紋時，從檔頭讀完整內容計算。拒絕目錄與 reparse point。 |
| `checkedPath(root, relative)` | 檢查受管理相對路徑，拒絕根路徑、`.`、`..` 與危險片段，再接到輸出根目錄。 |
| `missing(path)` | 判斷是否確實不存在；權限等其他錯誤不能假裝成不存在。 |
| `parentsExist(root, parent)` | 逐層檢查受管理父目錄是否存在，並拒絕非目錄或 reparse point。 |
| `Handle::~Handle()` | 自動關閉包住的 Windows handle。 |
| `DirectoryGuard::~DirectoryGuard()` | 自動釋放所持有的目錄 handles。 |

`reparse point` 包含 Windows junction／某些符號連結情況；這些檢查避免下載路徑被導向其他目錄。

### 9.3 FileDownload 的所有方法

| 方法 | 功能簡述 |
|---|---|
| 公開 `FileDownload(...)` 建構子 | 建立新下載，轉交內部建構子，要求建立新的 `.part`。 |
| 私有 `FileDownload(..., bool createNew)` 建構子 | 計算根目錄、角色與檔名，檢查路徑長度、保護父目錄。新下載拒絕既有正式檔；restore 可跳過建立暫存。 |
| `FileDownload::~FileDownload()` | 釋放 Impl；由 Impl 負責 handle 與暫存清理。 |
| `FileDownload::Impl::openPart()` | 用 CREATE_NEW 建立獨占 `.part`，重設接收量與指紋；不覆寫同名既有檔。 |
| `FileDownload::Impl::checkOwnedFile()` | 比對正式檔的 volume 與 file index，確認仍是原本持有的檔案。 |
| `FileDownload::Impl::~Impl()` | 關閉寫入 handle，刪除仍標記持有的 `.part`，再釋放目錄 handles。 |
| `write(data, size)` | 循環 `WriteFile()` 寫入二進位 bytes，更新累計長度與內容指紋，檢查溢位。 |
| `commit()` | Flush、取得檔案身分、關閉 `.part` handle，再 rename 成正式檔；更新完成狀態。首次發布不允許覆寫。 |
| `rewrite(content, checkpoint)` | 僅對已完成且持有的檔案改寫：驗證身分、建立新 `.part`、在關鍵點呼叫 checkpoint、寫入並 commit。 |
| `relocate(outputDir)` | 把已完成檔移到新的深度根目錄；先驗證原檔、保護目的路徑，不重新從網路下載。 |
| `path()` | 回傳正式檔路徑。 |
| `bytes()` | 完成後回傳正式檔容量；尚未完成則回傳目前暫存接收量。改寫中仍可保留舊正式檔容量的意義。 |
| `stamp()` | 取得目前 `.part` 或正式檔的身分、長度與指紋，供 manifest 記錄。 |
| 靜態 `restore(...)` | 開啟既有正式檔並完整驗證 stamp，建立可繼續參與離線改寫／搬移的 FileDownload 物件。 |

### 9.4 StateFile 的所有方法

| 方法 | 功能簡述 |
|---|---|
| `StateFile(outputDir)` | 正規化與保護輸出根目錄，建立獨占 `.download_lock`，避免兩個程序操作同一輸出。 |
| `~StateFile()` | 釋放 Impl；關閉任務鎖與目錄 handles。lock 使用 DELETE_ON_CLOSE。 |
| `root()` | 回傳輸出根目錄。 |
| `exists()` | 判斷 `.download_state.txt` 是否存在。 |
| `inspect(relative)` | 安全開啟並取得檔案 stamp；不存在回傳 nullopt，其他異常回報錯誤。 |
| `readFile(relative)` | 安全讀取受管理路徑的全部 bytes，供原稿／改寫比對等使用。 |
| `read()` | 記住目前狀態檔 stamp，再讀取狀態文字，方便後續確認沒有被外部替換。 |
| `write(text)` | 驗證舊 state，建立獨特 `.tmp`，完整寫入、Flush，再替換正式 state。失敗清除本次暫存。 |
| `remove(relative, expected, complete)` | 開啟實際檔案、驗證身分與必要的內容，再透過 handle 刪除；未完成暫存可以只驗身分。 |

### 9.5 Windows API

| API | 在本程式的用途 |
|---|---|
| `GetLastError()` | 取得 Windows 檔案／handle 操作失敗原因。 |
| `GetFileAttributesW()` | 查詢路徑是否存在、是否目錄／reparse point。 |
| `CreateFileW()` | 依參數建立或開啟檔案，也能開目錄及任務鎖；不是每次呼叫都「新建一份檔案」。 |
| `GetFileInformationByHandle()` | 取得檔案屬性、容量、volume serial 與 file index。 |
| `GetFinalPathNameByHandleW()` | 查詢 handle 實際解析到的路徑，核對沒有被 junction 等導向其他位置。 |
| `CompareStringOrdinal()` | 在這裡用忽略大小寫方式比對 Windows 路徑。 |
| `WriteFile()`／`ReadFile()` | 寫入／讀取指定長度的原始 bytes；本程式使用同步 I/O。 |
| `FlushFileBuffers()` | 將暫存內容交由系統刷新至儲存裝置，再進行發布。 |
| `CloseHandle()` | 關閉一般檔案或目錄 handle。 |
| `MoveFileExW()` | rename／移動 `.part`、正式檔或 state；是否允許替換由 flags 決定。 |
| `DeleteFileW()` | 清除本次暫存檔或搬移時的 placeholder。 |
| `SetFilePointerEx()` | 將讀取位置移回檔頭，以便計算內容指紋。 |
| `GetCurrentProcessId()` | 組成狀態暫存檔名稱的一部分，搭配流水號。 |
| `SetFileInformationByHandle(..., FileDispositionInfo, ...)` | 對已開啟且驗證過的實際檔案設定刪除，供安全清理使用。 |

常見 flags：`CREATE_NEW` 代表同名已存在就失敗；`OPEN_EXISTING` 只開既有項目；`FILE_FLAG_OPEN_REPARSE_POINT` 供檢查連結本體；`FILE_FLAG_DELETE_ON_CLOSE` 用於任務鎖；`MOVEFILE_REPLACE_EXISTING` 只有允許替換時才使用。

下載時檔案生命週期為：

```text
FileDownload 建構 → 建立新的 file.part
                  → write() 多次
                  → HTTP 確認內容完整，管理層記錄 ready
                  → commit()：Flush、關閉、rename
                  → 更新正式檔紀錄

途中例外／取消 → 解構清除未發布的 .part
程序被強制終止 → 下次由 state 根據已保存的寫入紀錄恢復／清理
```

<a id="parser"></a>
## 10. parser.cpp：URL、HTML、CSS 與連結改寫

來源：[parser.cpp](src/parser.cpp)、[parser.h](include/parser.h)。此模組主要處理字串，沒有建立 socket，也沒有向伺服器發 request。

### 10.1 重要資料結構

| 資料 | 用途 |
|---|---|
| `Url` | 分開保存 scheme、host、port、path、query 與 IPv6 標記；網路請求不包含 fragment。 |
| `DocumentKind` | Binary／Html／Css。決定是否需要保留原稿與探索連結。 |
| `LinkSyntax` | 記住連結來自 HTML attribute、CSS 字串、未加引號的 CSS url 或 srcset 清單，供改寫時正確 escape。 |
| `LinkReference` | 連結在來源中的 begin／length、解析後 URL、是否資源、是否導覽、引號與語法。 |
| `SourceRange` | 來源文字的一段位置與長度。 |
| `EmbeddedContent` | style attribute、style 區塊或 srcset 的內容與內部連結；它有自己的來源座標。 |
| `ParsedDocument` | 本文件的連結、內嵌內容及 base attributes，供展開與改寫共用。 |
| `Attribute`、`Tag`、`Replacement` | `.cpp` 內部暫用資料：HTML 屬性／標籤、待替換文字區段。 |

### 10.2 URL 相關函式

| 函式／方法 | 功能簡述 |
|---|---|
| `lower(value)` | 轉小寫，供 scheme、host、tag 等比對。 |
| `validateCharacters(value)` | 檢查 URL 為允許的 ASCII 字元、拒絕空白／反斜線／控制字元，並驗證 `%HH`。 |
| `normalizePath(input)` | 移除路徑中的 `.`／`..`，保留有意義的空 segment，不任意把雙斜線合併。 |
| `Url::authority()` | 回傳 host 與必要的 port；IPv6 host 加回方括號。 |
| `Url::target()` | 回傳 path + query，供 GET request target 使用。 |
| `Url::str()` | 將欄位組成正規化完整 URL，供 map／去重使用。 |
| `parseNetworkURL(input, allowHttps)` | 內部 URL parser：解析 scheme、authority、port、path、query，去掉 fragment；可依參數容許 HTTPS 文字。 |
| `parseURL(input)` | 對下載入口使用的 HTTP URL parser；不容許 HTTPS 下載。 |
| `resolveURL(base, reference)` | 解析 HTTP redirect 等相對 URL，處理 `/`、`../`、query、`//host` 等情況。 |
| `absoluteReference(base, value)` | 解析文件內連結，處理原始 byte 的 percent-encoding、保留 fragment，只接受 HTTP／HTTPS 引用，無效或其他 scheme 回傳空字串。 |

例如 base 為 `http://example.test/a/index.html`、reference 為 `../img/p.png#top`，文件引用會成為 `http://example.test/img/p.png#top`；真正下載時以不含 `#top` 的 URL 去重，改寫時再保留 fragment。

解析文件裡的 HTTPS 字串只是為了保留正確線上連結，不表示 HTTP client 已經支援 TLS。

### 10.3 HTML／CSS tokenizer helper

| 函式 | 功能簡述 |
|---|---|
| `space(c)` | 判斷 HTML／CSS 使用的空白字元。 |
| `trimSpace(text)` | 移除前後空白。 |
| `appendUtf8(output, code)` | 將 Unicode code point 編成 UTF-8；非法值轉為替代字元。 |
| `decodeEntities(text)` | 解碼常見 HTML named entity 與十進位／十六進位 numeric entity，例如 `&amp;`、`&#65;`。 |
| `cssWhitespace(text, position)` | 跳過 CSS 空白與 `/* ... */` 註解。 |
| `cssEscape(text, position, output)` | 解碼 CSS 反斜線 escape、十六進位 code point 與接續行。 |
| `cssString(text, position, link)` | 讀取有引號 CSS 字串，保存來源位置與解碼後內容，拒絕未結束字串。 |
| `cssLinks(text, base)` | 掃描 CSS `url(...)` 與 `@import`，產生資源引用；避開一般字串／註解中的假 URL。 |
| `cssLinks` 裡的 `add` lambda | 將 CSS 引用解析為絕對 URL，標記為資源，再加入結果。 |
| `htmlTags(text)` | 逐字掃描標籤與屬性，處理引號、註解與 script／style 等 raw content，記住來源位置。 |
| `attributeNamed(tag, name)` | 查詢某個標籤的指定屬性，找不到回傳 nullptr。 |
| `relContains(tag, token)` | 判斷 link 的 rel 清單是否包含 stylesheet／icon 等值。 |
| `srcsetLinks(text, base)` | 解析 srcset 的候選 URL，保留其位置，略過 data URL。 |

這是自行撰寫的簡單 tokenizer，並非完整瀏覽器引擎；不執行 JavaScript，也不提供完整 HTML 錯誤修復。

### 10.4 提取與改寫函式

| 函式／區域 lambda | 功能簡述 |
|---|---|
| `documentKind(contentType, url)` | 優先依 MIME 判斷 HTML／CSS；只有缺少 MIME 或 application/octet-stream 時才用副檔名輔助，其餘視為 Binary。 |
| `extractLinks(source, kind, documentUrl)` | HTML 呼叫 tokenizer，處理 base、src／href／style／srcset 等；CSS 呼叫 cssLinks；Binary 回傳空文件。 |
| `resourceURLs(document)` | 從一般與內嵌引用中收集 resource URL，交給 downloader 排同深度工作。 |
| `resourceURLs` 裡的 `append` lambda | 將一組 references 中標記 resource 的 URL 加入結果。 |
| `pageURLs(document)` | 收集標記 navigation 的連結；目前只有 a／area 的 href 參與一般深度遞迴。 |
| `replaceRanges(source, replacements)` | 依來源位置排序後組成新文字，拒絕重疊／越界替換；不靠不斷改變原字串的位置來替換。 |
| `htmlEscape(value)` | 重新編碼 HTML 屬性中的 `&`、引號、尖括號。 |
| `cssQuote(value, quote)` | escape CSS 引號與反斜線。 |
| `rewriteLinks(source, document, localPath, completed)` | 依成功檔案 mapping 產生相對路徑，改寫一般／內嵌引用，移除 base href 屬性，回傳新文字。 |
| `rewriteLinks` 裡的 `rewritten` lambda | 處理一個引用：查 mapping、保留 fragment、依原語法 escape／加引號；無本機目標就保留絕對線上 URL。 |

`form action` 可以被記錄供連結改寫，但不會自動提交表單或發 POST。解析哪些屬性為資源／導覽，請直接對照 `extractLinks()` 中的判斷。

改寫使用最初保留的原稿，避免 Resume 後把已經改成 `../../...` 的本機相對路徑，再錯當成網站相對 URL。

<a id="filter"></a>
## 11. filter.cpp：類型與大小篩選

來源：[filter.cpp](src/filter.cpp)、[filter.h](include/filter.h)。

| 函式 | 功能簡述 |
|---|---|
| `lower(value)` | 將類型與單位文字轉小寫。 |
| `normalizeFileType(type)` | 移除開頭的點、轉小寫，將 jpeg→jpg、htm→html、all→空字串；檢查長度與字元。 |
| `parseSize(text)` | 解析整數與 B／KB／MB／GB 單位，KB=1024，檢查數值與乘法溢位，回傳 bytes。 |
| `matchesType(config, response, url)` | 無類型條件就通過；先查 Content-Type 對照表，無對應時以 URL 副檔名輔助。 |
| `matchesSize(config, size)` | 同時檢查 `size > minSize` 與 `size <= maxSize`，未設定的一邊不限制。 |

例子：`--type jpg --min-size 100KB --max-size 1MB` 表示類型要符合 JPG，且 `102400 < size <= 1048576`。

注意 `documentKind()` 與 `matchesType()` 的用途及 fallback 規則不同：前者判斷要不要當 HTML／CSS 解析；後者判斷是否保存使用者指定的類型。

本模組只回傳判斷結果。是否停止 body、清除 `.part`、繼續探索 HTML／CSS，由 `downloader.cpp` 決定。類型以 metadata／副檔名判斷，沒有新增圖片解碼或內容格式偵測。

<a id="worker-pool"></a>
## 12. worker_pool.cpp：工作佇列與執行緒

來源：[worker_pool.cpp](src/worker_pool.cpp)、[worker_pool.h](include/worker_pool.h)。

| 方法 | 功能簡述 |
|---|---|
| `WorkerPool(count)` | 檢查 count>0，建立固定數量執行緒；若中途建立失敗，喚醒並 join 已建立的 threads 後再丟出例外。 |
| `~WorkerPool()` | 設 stopping、喚醒等待者、join 所有 worker。worker 會處理已排入的工作後結束。 |
| `submit(job)` | 加鎖將 callable 放入 jobs，解鎖後喚醒一個 worker。 |
| `waitIdle()` | 等到 jobs 為空且 active 為 0；若 pool 捕捉到未處理例外，將其重新丟回呼叫端。 |
| `worker()` | 等工作，取出後 active++，解鎖執行 job；完成後 active--，必要時通知 idle。未處理例外會記錄並清除待派工作。 |

| C++ 同步 API | 在這裡做什麼 |
|---|---|
| `std::thread(...)` | 建立 worker 執行緒。 |
| `std::thread::join()` | 等到執行緒真正結束，避免程式仍有背景工作就清理 Winsock／資料。 |
| `std::mutex`、`std::lock_guard` | 保護 jobs、active、stopping 與 error。lock_guard 離開作用域自動解鎖。 |
| `std::unique_lock` | 可讓 condition_variable 在等待時暫時釋放 mutex，醒來再重新取得。 |
| `condition_variable::wait(lock, predicate)` | 等待「有工作／停止」或「完全閒置」；predicate 防止假喚醒造成錯誤。 |
| `notify_one()`／`notify_all()` | 提醒一個／全部等待中的執行緒重新檢查條件。 |
| `std::current_exception()`／`std::rethrow_exception()` | 捕捉例外為 exception_ptr，再交回管理執行緒處理。 |

請特別看 `worker()` 的大括號：鎖只包住取工作與更新計數，`job()` 是在鎖外執行，否則網路工作會被串成單工。

程式有兩種不同佇列：

- `downloader` 的 `pending`：依深度管理 URL，決定工作順序。
- `WorkerPool` 的 `jobs`：已提交、等待某個 worker 執行的函式。

`waitIdle()` 只代表已提交的這一批結束。manager 還必須檢查 pending，因為剛完成的 HTML／CSS 可能又發現新 URL。

<a id="state"></a>
## 13. state.cpp：任務保存、Resume 與 Restart

來源：[state.cpp](src/state.cpp)、[state.h](include/state.h)。主入口在 `TaskSession` 建構子；它在真正連網前就執行。

### 13.1 狀態資料

| 型別／欄位 | 意義 |
|---|---|
| `SavedFile` | 相對輸出根目錄的路徑，以及預期 `FileStamp`。 |
| `SavedWrite` | 尚在處理的 `.part`、預定正式路徑、寫入角色與 ready 標記。 |
| `WriteKind` | 正常下載 Download、原稿 Original、離線改寫 Rewrite。 |
| `SavedTask` | 一個 URL 的深度、狀態、alias、回應、原稿、接收量、正式檔、原稿檔與待處理寫入。 |
| `SavedState` | 整個任務的設定、累積時間／接收量、Restart 標記及 tasks map。 |
| `TaskSession` | 管理 SavedState，並透過 StateFile 存取實際檔案。 |
| `StateError` | 狀態驗證／保存失敗的例外；繼承 runtime_error 的建構子，沒有另外的 `.cpp` 建構流程。 |
| `storedDepth`／`originalDepth` | 正式檔與原稿目前存放的深度。 |
| `moveDepth` | -1 表示沒有待恢復的移動；其他值記錄搬移目的深度。 |

| `SavedStatus` | 意義 |
|---|---|
| Pending | 等待處理。 |
| Running | 本次正在處理，意外終止後可重新排程。 |
| Completed | 正式檔已有完成紀錄。 |
| Failed | 下載失敗；Resume 可重試。 |
| Skipped | 因外站或不支援 URL 等政策略過，未作為可下載物件處理。 |
| Alias | 此 URL 共用另一個主要 URL 的結果。 |
| Explored | 已處理但被篩除，沒有正式輸出檔。HTML／CSS 已完整探索；非文件物件可能在 header 或超出上限時就停止接收。 |

`SavedStatus` 是持久化工作狀態；`progress.h` 的 `ObjectStatus` 是畫面狀態，兩者不必一模一樣。例如 Explored 在畫面顯示為 Skipped。

### 13.2 所有自訂函式與方法

| 函式／方法 | 功能簡述 |
|---|---|
| `writeStamp(out, stamp)` | 將檔案大小、指紋、volume 與 index 寫入文字串流。 |
| `readStamp(in)` | 反向解析 FileStamp，缺欄位或格式不對就報錯。 |
| `writeFile(out, optionalFile)` | 保存是否有檔案紀錄；有則寫入相對路徑與 stamp。這是自訂小寫函式，和 Win32 的 `WriteFile` 不同。 |
| `readFile(in)` | 反向解析可選的 SavedFile；不是直接開磁碟檔案。 |
| `serialize(state)` | 將完整任務轉成版本 2 的文字，包含設定、tasks、原稿、寫入中紀錄與 END。 |
| `deserialize(text)` | 解析版本 1／2，檢查數量、狀態、深度、設定範圍與結尾；版本 1 預設單 worker、無篩選。 |
| `TaskSession(config, ask)` | 取得輸出鎖，讀舊任務、確認 URL／參數、處理 Resume／Restart 或建立新入口工作，最後存檔。未指定模式時可呼叫 ask callback。 |
| `TaskSession::record(path, stamp)` | 將實際檔案轉為相對根目錄的 SavedFile，不自行寫 state。 |
| `TaskSession::validatePaths(config)` | 驗證根 URL、alias 關係、最小／存放深度對應的預期路徑、正式檔與 pending write 是否一致。 |
| `validatePaths` 裡的 `expected` lambda | 從 URL、深度與角色重新計算合法位置，供比對 manifest。 |
| `TaskSession::recoverWrites()` | 處理 rename 已發生但 state 還沒更新的情況，驗證並清理登記的 `.part`，恢復搬移位置。 |
| `TaskSession::clearDownloads(beforeDelete)` | 先驗證所有管理檔，再呼叫 beforeDelete 保存意圖，最後只刪除本任務記錄的產物。 |
| Restart 分支的 `beforeDelete` lambda | 先將 restarting=true 保存，讓清理到一半被終止時，下次能完成同一次 Restart。 |
| `TaskSession::save(elapsed, totalReceived)` | 更新根目錄 metadata、累積時間與接收量，serialize 後交給 StateFile::write；失敗轉成 StateError。 |

### 13.3 使用的標準函式庫與寫入次序

| 工具 | 用途 |
|---|---|
| `std::ostringstream`／`std::istringstream` | 在記憶體中產生／解析狀態文字。 |
| `std::quoted()` | 保存與解析包含引號、反斜線、空白等內容的字串。原稿也可能跨多行，不能假設 state 每行就是一筆 URL。 |
| `std::setprecision(17)` | 保存 double 時保留足夠精度。 |
| `std::isfinite()` | 拒絕損壞 state 中的 NaN／無限時間。 |
| `std::filesystem::u8path()` | 從 UTF-8 紀錄重建本機路徑。 |

本 `.cpp` 沒有直接呼叫 Win32 寫檔 API；實際 I/O 由 storage 提供。

重要次序：先保存「正在寫哪個暫存」→ 完整接收並驗證後保存 `ready=true` 與最新 stamp → rename → 保存正式檔紀錄。若在 rename 後終止，下次就能查出同一個實體檔已經出現在 target，補完紀錄。

Resume 會驗證正式檔：有效者共用、遺失者重抓、被外部修改者拒絕覆寫。原始 HTML／CSS 也保存在 manifest，因此恢復探索不需要重新抓完成頁面。

<a id="progress"></a>
## 14. progress.cpp：即時進度與統計

來源：[progress.cpp](src/progress.cpp)、[progress.h](include/progress.h)。

### 14.1 自訂函式與所有方法

| 函式／方法 | 功能簡述 |
|---|---|
| `active(status)` | Connecting／Downloading 才算目前 active。 |
| `statusName(status)` | 將狀態 enum 轉成畫面文字。 |
| `decimal(value)` | 格式化為一位小數字串。 |
| `objectText(object)` | 組成一個物件的 URL、檔名、HTTP、類型、bytes、進度、速度、ETA 與訊息。 |
| `overallText(state)` | 組成整體 files、saved、received、elapsed、active／pending 等統計行。 |
| `fit(line, width)` | 截短過長文字，避免切斷 UTF-8 code point；不是完整中文字顯示寬度演算法。 |
| `Progress(config, priorElapsed)` | 保存設定與先前時間，啟動 display 執行緒執行 showProgress。 |
| `~Progress()` | 呼叫 finish，確保顯示執行緒結束；不會把已完成的結果再次改成 Stopped。 |
| `queued(url, depth)` | 新增等待列；已有 URL 則只更新較小深度。 |
| `begin(url)` | 改為 Connecting，記錄此物件開始時間。 |
| `redirect(url, target)` | 更新畫面上的最終／目前目標 URL。 |
| `headers(url, response)` | 設為 Downloading，更新狀態碼、類型、最終 URL 與已知總長度。 |
| `setPath(url, path)` | 更新本機路徑。 |
| `received(url, bytes)` | 累加 body 接收量。 |
| `completed(url, saved)` | 標記成功保存、保存容量與結束時間。 |
| `savedSize(url, saved)` | 離線改寫後更新正式檔容量，不增加接收流量。 |
| `restored(url, response, path, received, saved)` | 重建舊完成檔的畫面，標記 restored，避免重複加入本次流量。 |
| `failed(url, reason)` | 標示失敗與原因，記錄結束時間。已完成檔仍可能因後續改寫失敗而同時保有容量。 |
| `skipped(url, depth, reason)` | 新增或更新政策性排除狀態。 |
| `reused(url, source)` | alias 共用結果，顯示 Reused，不重複算保存檔案。 |
| `waiting(url, source)` | 表示此 alias 等待另一個工作結果，歸入 pending 而不占 active 下載數。 |
| `filtered(url, reason, restored, received)` | 顯示篩除結果為 Skipped、移除輸出路徑；恢復時標記舊流量。 |
| `phase(value)` | 更新 Downloading／Placing files／Rewriting links 等階段文字。 |
| `snapshot()` | 在鎖內複製目前資料，計算每物件速度／百分比／ETA 與整體統計，回傳快照。 |
| `finish(status)` | 設停止與結束時間、標記仍 active 的工作為 Cancelled，喚醒並 join 顯示執行緒。 |
| `showProgress()` | 約每 300ms 取得快照並輸出；支援 ANSI 時刷新畫面，否則印出有變化的物件與整體統計；結束恢復 console mode／游標。 |

### 14.2 Windows 與同步 API

| API／工具 | 在這裡的用途 |
|---|---|
| `GetStdHandle(STD_OUTPUT_HANDLE)` | 取得標準輸出 handle。 |
| `GetConsoleMode()` | 判斷是否為 console 並記住原模式。 |
| `SetConsoleMode()` | 啟用 ENABLE_VIRTUAL_TERMINAL_PROCESSING，最後恢復原模式。 |
| `GetConsoleScreenBufferInfo()` | 取得可用畫面寬高，決定顯示列數與截短長度。 |
| `wake.wait_for(..., 300ms, predicate)` | 顯示迴圈定期等待，也可以在 finish 時提早被喚醒。 |
| `wake.notify_all()` | 通知顯示執行緒停止等待。 |
| `display.joinable()`／`display.join()` | 確認有執行緒可等待，再等它結束。 |
| `std::mutex`／`lock_guard`／`unique_lock` | 保護所有物件資料與顯示生命週期；畫面 I/O 使用取得的快照。 |

`\x1b[H` 等是寫入終端機的 ANSI 控制序列，用來移動游標、清畫面或隱藏游標；不是 HTTP 內容，也不是另外的下載 API。

### 14.3 三組容易混淆的數字

```text
物件平均速度 = 此物件收到的 body bytes / 此物件處理秒數
百分比       = received / Content-Length × 100%
ETA          = 尚餘 bytes / 速度
整體速度     = 本次收到的 body bytes / 本次啟動秒數
```

沒有總長度時百分比與 ETA 顯示 N/A；速度為 0 時無法估 ETA；已知空檔可以是 100%。

- **Received bytes** 是本次 body 流量，包括最後失敗或篩掉但已收到的內容；不包含 HTTP header。Resume 不重複計入舊物件流量。
- **Saved bytes** 是成功保存檔案的目前容量；HTML 改寫後可能與原始接收長度不同。
- **Elapsed seconds** 延續先前任務時間；main 顯示的 **This run seconds** 只計這次啟動。

全域完成數以 downloaded 標記統計，因此「檔案已下載，但之後離線改寫失敗」可能同時出現完成檔與錯誤，應一起看最後錯誤訊息。

<a id="downloader"></a>
## 15. downloader.cpp：把所有功能接起來

來源：[downloader.cpp](src/downloader.cpp)、[downloader.h](include/downloader.h)。這是最需要分段閱讀的檔案；對外只有 `startDownload()`，大部分流程放在它內部的 lambda。

### 15.1 對外結果與內部資料

| 資料 | 用途 |
|---|---|
| `DownloadResult` | 入口回應／路徑、完成檔數、保存容量、本次接收量、錯誤與排除結果。 |
| `DownloadedObject` | 一個已處理物件的 response、可選 FileDownload、原稿、ParsedDocument、畫面主 URL，以及最小／保存／展開深度。 |
| `pending` | `map<int, deque<string>>`，依深度由小到大取 URL；同一深度 FIFO。 |
| `depths` | 各 URL 目前發現的最小深度。 |
| `objects` | 已處理物件的主資料；alias 用 index 指向同一個物件。 |
| `completed` | URL／alias → objects index。名稱雖叫 completed，也包含已處理但被篩除的物件，不能直接拿其大小當成功檔數。 |
| `failed`／`excluded` | 本次已失敗／政策排除的 URL，避免反覆處理。 |
| `Reservation`／`reservations` | URL 的處理權；owner 是目前負責工作，claimant 保留原先認領者以幫助偵測循環。 |
| `Deferred`／`waiters` | 等待其他 owner 共用結果的工作、其 alias 前段與深度。 |
| `managerMutex` | 保護 URL 關係、pending、state 與累計資料，不能跨網路 I/O 持有。 |
| `fatal` | 跨 worker 保存致命例外，回到管理流程後重丟。 |

### 15.2 所有具名流程函式／lambda

| 函式／lambda | 功能簡述 |
|---|---|
| `startDownload(config, stop, progress, session)` | 重建既有結果、派發工作、等待全部探索完成、整理深度、離線改寫，最後彙整結果。 |
| `checkpoint` | 以目前畫面 elapsed、舊累積流量＋本次流量，呼叫 session.save。 |
| `schedule(reference, depth)` | 正規化 URL、檢查外站；只在首次發現或深度變小時加入 pending，同步建立 task／畫面列。 |
| `expand(index, depth)` | 更新物件最小深度；必要時重新展開 parsed document。資源同深度、導覽連結在允許範圍內加 1。 |
| `recordAliases(index, aliases, depth)` | 將多個 URL 指向同物件、更新 Alias 紀錄與最小深度，呼叫 expand。 |
| `release(owner)` | 釋放由該 owner 持有的所有 reservation。 |
| `finishAliases(owner, index, aliases, depth)` | 完成主工作與所有等待者的 alias mapping，展開必要連結，再釋放處理權。 |
| `failOwner(owner, aliases, reason)` | 將 owner、其 redirect 前段與等待者標為失敗，清理 reservation，加入錯誤；若影響入口則中止任務。 |
| `download(requested, depth)` | 單一工作主體：檢查是否已處理，更新 Running，呼叫 HTTP、篩選／保存、處理 alias 與錯誤。 |
| `download` 裡的 `discard` | 釋放 FileDownload，讓未完成 `.part` 被清理，再清除該 task 的 writing 紀錄。 |
| `download` 裡的 `saveObject` | 解析原稿，發布符合條件的檔案，或記錄 Explored 篩除；加入 objects、完成 alias、展開新工作並存檔。 |

### 15.3 沒有名稱、但一定要看的 callback

| 位置 | 處理內容 |
|---|---|
| `downloadHTTP` 的 header lambda | 分類 HTML／CSS／Binary、判斷類型與已知大小、更新回應資料；符合時建立 FileDownload 並登記 `.part`，不符的 Binary 可以立即結束接收。 |
| `downloadHTTP` 的 body lambda | 檢查取消、累加流量、更新進度，保留 HTML／CSS 原稿；超上限清除暫存，Binary 可以停止，文件仍讀完供探索；有 FileDownload 才寫 bytes。 |
| `downloadHTTP` 的 beforeRequest lambda | 真正連線前檢查已有結果、失敗紀錄及 reservation，決定認領、共用或移交。 |
| `workers.submit(...)` 裡的 job lambda | 執行 download，捕捉取消；致命例外存進 fatal 並設 stop，讓其他 worker 也安全退出。 |
| `object.file->rewrite(...)` 的 checkpoint lambda | 登記改寫暫存與 ready 狀態，保存 manifest，供意外終止後恢復。 |

下列三個 struct 被直接丟出作為流程訊號，沒有繼承 std::exception，也不是三個網路 API：

| 訊號 | 觸發後如何處理 |
|---|---|
| `ReuseDownload{index}` | 目標已處理，直接使用 objects[index]，不用再發 request。 |
| `DeferDownload{target}` | 目標正由別的 worker 處理，把 alias 與等待者移交給 owner，讓目前 worker 返回。 |
| `FilteredDownload{}` | 篩選決定停止 Binary 接收，轉為篩除紀錄，不當下載失敗。 |

### 15.4 startDownload 的實際區塊順序

1. 建立 pending、depths、objects、reservation、checkpoint 等資料／lambda。
2. 從 SavedState 重建 Completed 與 Explored 物件。完成檔要 restore 驗證；文件用保存的 source 重新 parse。重建未完成佇列，展開既有文件。
3. 建立固定 N 個 worker；從 pending 取最小深度的一批，submit、waitIdle、檢查 fatal／stop，再處理下一批。
4. 所有探索工作結束後，將 minDepth 比 storedDepth 更小的正式檔 relocate 到正確層。
5. 只將 `object.file != nullptr` 的成功檔放入 URL-to-local-path mapping。
6. 逐份 HTML／CSS 從原稿生成 rewritten 內容；有改變時保存 `.original` 並 rewrite；每個重要完成點 checkpoint。
7. 從入口 URL 的 mapping 找出根物件；只統計有正式檔的物件，保存最終狀態並回傳。

### 15.5 為何多工仍保證深度正確

管理流程在一批工作結束前不開始下一批，並始終取 pending 中的最小深度。即使 CSS 比另一個 HTML 慢，它新發現的同層資源仍會先於較深頁處理。

`depths` 與 `expandedDepth` 再提供第二層保障：較淺 alias 被發現時，可用保留的 parsed document 重新展開，不必重抓文件；最後必要時搬移檔案，再依最終位置改寫連結。

### 15.6 多個 redirect 指到同一檔案

假設 A→C、B→C：

1. 先取得 C reservation 的工作負責真正下載 C。
2. 另一個工作在 beforeRequest 看見 C 已有 owner，丟出 DeferDownload。
3. catch 將該工作連同其等待者移交，記為 Waiting，worker 返回工作池繼續做其他事。
4. owner 完成後，finishAliases 將 A、B、C 映射到同一物件，完成數與容量只算一次。
5. 若 owner 失敗，由 failOwner 更新等待者；若移交形成等待自己的循環，回報 redirect cycle。

這裡不讓 worker 阻塞等另一個 worker，避免 A 等 B、B 等 A。catch DeferDownload 時也要重新檢查 owner，因為另一個 worker 可能剛好完成或移交。

### 15.7 鎖的三個層次

| 鎖 | 保護什麼 | 不應包住什麼 |
|---|---|---|
| WorkerPool 的 mutex | jobs、active、stopping | 實際 job 的網路工作。 |
| downloader 的 managerMutex | 共享 URL／alias、state、統計 | connect／send／recv 等等待。狀態落盤會在管理同步範圍內執行。 |
| Progress 的 mutex | 畫面資料、快照、停止顯示 | 長時間輸出整個畫面；顯示使用已取得快照。 |

callback 可能在 worker 執行緒中呼叫，所以它們更新共用資料時也需要同步。執行 startDownload 的管理執行緒會在 `waitIdle()` 或 worker 已全部結束後，繼續讀取這些共享結果。

本 `.cpp` 沒有直接呼叫 Winsock／Win32 API；它透過 http、storage 等模組協調操作。

<a id="recovery"></a>
## 16. 停止、恢復與失敗時的完整流程

### 16.1 Ctrl+C

```text
Windows 發出 console event
  → handleConsoleEvent()：atomic stop = true
  → manager／HTTP wait／body callback 檢查 stop
  → checkCancelled() 丟出 Cancelled
  → worker 工作離開，未發布的 FileDownload 清理 .part
  → worker pool 等所有工作退出並 join
  → 外層 checkpoint 保存待處理狀態
  → Progress::finish("Cancelled") 結束畫面
  → main 回傳 2
```

handler 不直接存檔，是因為一般清理流程需要鎖、磁碟 I/O 與等待執行緒，應由正常執行路徑完成。socket 等待每約 100ms 檢查停止；同步 DNS 等待仍有前述限制。

### 16.2 再次使用 `--resume`

1. StateFile 取得輸出鎖；TaskSession 解析原 manifest。
2. 檢查 URL 與明確輸入參數；未輸入的深度、worker、篩選等載入原值。
3. 驗證路徑，處理登記中的寫入／搬移，確認正式檔身分與內容。
4. Running／Failed 回到 Pending，遺失的完成檔也回到 Pending。
5. downloader 對有效完成檔呼叫 restore，從保存的 source 重新 parse；Explored 文件也可重新展開。
6. 只下載還需要的物件，最後再按成功結果改寫文件。

例如首頁與 logo 已完成、bg.jpg 尚未完成，重開時可直接用本機紀錄探索首頁，再只重抓 bg.jpg。這是「以物件為單位恢復」，未完成檔從頭下載，沒有實作 HTTP Range 的 byte-level 續傳。

### 16.3 使用 `--restart`

先驗證原任務與所有受管理檔案，再保存 restarting 意圖，只刪除 manifest 追蹤且驗證通過的正式檔、原稿與相關暫存，重設 tasks 與統計。輸出目錄裡自己放的筆記不在管理紀錄中，不會因 Restart 被整個目錄清空。

若正式檔已被外部修改，程式會拒絕刪除／覆寫；沒有 manifest 的舊下載也不能假裝知道它們的來源，應使用新輸出目錄。

### 16.4 四種不同的結束情況

| 情況 | 行為 |
|---|---|
| 類型／大小不符 | 記為排除，不算成功保存，也不是下載錯誤；文件仍需探索。 |
| 子物件 404、截斷等 | 記錄錯誤，繼續其他工作；最後回傳 1。 |
| 入口失敗或狀態保存等致命錯誤 | 通知其他 worker 停止，清理並回報失敗；不能繼續製造不受追蹤的正式檔。 |
| 使用者取消 | 保存工作狀態並回傳 2，供 Resume 使用。 |

<a id="cpp"></a>
## 17. 常見 C++ 寫法與標準函式庫

### 17.1 Lambda、callback 與參考

`downloader.cpp` 裡的實際寫法：

```cpp
auto checkpoint = [&] {
    session.save(progress.snapshot().elapsed,
                 previousReceived + result.receivedBytes);
};
```

`checkpoint` 是一個可呼叫物件，之後寫 `checkpoint();` 就會執行裡面的程式。`[&]` 表示透過參考使用外層的 session、progress、result 等變數，所以看到的是當前資料。

工作提交使用 `[&, requested, depth]`：共用資料透過參考，但每個 job 的 URL 與 depth 各自複製一份，避免工作開始時讀到迴圈變數的新值。

callback 是把這種可呼叫物件當參數交給另一個函式。`downloadHTTP()` 不決定如何存檔，只在收到內容時呼叫 `onBody(data, size)`；實際寫入行為由呼叫端提供。

`const Config&` 是唯讀參考，避免複製整份設定；`auto& saved = session.state` 是同一份 state 的別名，修改 saved 就是在修改 session.state。

`object.member` 透過物件存取欄位／方法；`pointer->member` 透過指標存取，unique_ptr 也支援這個寫法。`nullptr` 表示沒有指向物件，例如篩除後的 `object.file` 可以為空。

### 17.2 RAII 與資源清理

RAII 是把資源綁在物件生命週期：建構取得資源，解構釋放。例子包含：

- Socket 解構關 socket；WinsockSession 解構清理 Winsock。
- Handle／DirectoryGuard 解構關 Windows handles。
- FileDownload 解構釋放其 Impl，處理尚未發布的暫存。
- lock_guard 解構解鎖；WorkerPool／Progress 結束時 join 執行緒。

正常 return 與例外離開作用域都會呼叫這些解構子，所以不必在每個失敗分支重寫所有清理程式。作業系統強制終止程序時不會保證跑完 C++ 解構流程，因此仍需要 manifest 的恢復設計。

### 17.3 常見工具依使用位置分類

| 工具／函式 | 主要使用檔案 | 功能簡述 |
|---|---|---|
| `std::getline` | cli、progress | 讀一行 pipe 輸入，或拆解已格式化的顯示文字。 |
| `std::cout`／`std::cerr`、`std::flush` | main、cli、progress | 標準輸出、錯誤輸出；flush 讓提示與進度立即送出。 |
| `std::transform`、`std::tolower` | cli、http、parser、filter、storage | 逐字轉小寫，供 ASCII 名稱／類型比對。 |
| `std::isdigit`／`isalnum`／`isalpha`／`isxdigit` | http、parser、filter | 檢查數字、英數、字母與十六進位字元；不是完整 Unicode 文字分類器。 |
| `std::min`／`std::max` | 多個模組 | 限制一次 I/O 長度、選最小深度或處理畫面尺寸。 |
| `std::numeric_limits<T>::max()` | cli、http、filter、storage、downloader | 取得型別上限，檢查整數溢位或表示尚未知的最小深度。 |
| `std::find` | downloader | 檢查 alias 是否已存在，避免重複加入。 |
| `std::sort` | parser | 依來源位置排序 replacements，確保改寫次序。 |
| `std::function` | http、storage、state、worker_pool | 裝 callback／工作函式的型別；可以包 lambda。 |
| `std::unique_ptr`、`std::make_unique` | http、storage、downloader | 單一擁有者的動態物件管理；擁有者離開時自動釋放。 |
| `unique_ptr::reset()`／`swap()` | downloader、storage | 釋放目前物件，或交換持有的實作資料。 |
| `std::move` | 多個模組 | 允許移交字串、vector、job 或物件資源；它本身不會啟動執行緒。 |
| `std::optional`、`has_value()`、`value_or()` | common、http、state、progress | 表示可能沒有值，例如未知長度、無篩選、無檔案紀錄。 |
| `std::atomic::load()`／`store()` | common、main、downloader | 跨執行緒讀取／設定停止要求；memory_order_relaxed 的用途在此只是共享旗標，不承擔其他資料同步。 |
| `std::chrono::steady_clock::now()`、`duration` | main、http、progress | 單調時間、timeout、速度與 elapsed；不受一般系統時鐘調整影響。 |
| `std::ostringstream`／`istringstream` | http、storage、state、progress | 在記憶體中組字串、格式化或解析內容。 |
| `std::to_string()` | 多個模組 | 將數字轉成字串，用於 port、深度目錄、檔案名稱與訊息。 |
| `std::hex`、`setw`、`setfill`、`fixed`、`setprecision` | storage、state、progress、main | 格式化 URL 識別碼、時間與數值，不負責網路或檔案下載。 |
| `std::runtime_error`、`throw`／`try`／`catch` | 多個模組 | 傳遞錯誤並在適當層決定重試、停止或繼續其他工作。 |

### 17.4 字串與容器，讀迴圈前先認得這些

| 常見操作 | 意義 |
|---|---|
| `string::find`／`rfind`／`find_first_of`／`find_first_not_of`／`find_last_not_of` | 尋找字元／文字或指定集合位置；`std::string::npos` 表示找不到。 |
| `substr`／`compare` | 擷取片段／比較一段文字。 |
| `append`／`+=`／`erase`／`resize`／`clear` | 組合、消耗或重設 buffer。 |
| `data()`／`size()`／`c_str()` | 取得 bytes 指標、實際長度或給 C API 的結尾 NUL 字串。二進位 I/O 長度採 size，不採 strlen。 |
| `vector`、`push_back`／`emplace_back` | 可成長陣列，保存物件、連結、thread 或 handle。 |
| `deque`、`front`／`pop_front` | 適合從前端取工作的佇列。 |
| `map`、`find`／`at`／`operator[]` | 依 key 找資料；`at` 要求存在；`[]` 找不到時會插入預設值。map 依 key 排序，因此深度 map 的 begin 是最淺層。 |
| `set`、`insert`／`count` | 唯一值集合，記錄已失敗、已排除、已訪問等項目。 |
| `insert`／`emplace`／`erase`／`clear` | 加入、移除或清空容器資料；看使用的容器判斷具體形式。 |
| `begin`／`end`／`rbegin`／`rend` | 正向／反向走訪邊界；erase 迴圈要更新 iterator。 |

### 17.5 filesystem 路徑工具

| 工具／方法 | 主要使用位置與用途 |
|---|---|
| `std::filesystem::path`、`operator/`、`/=` | storage、common、state 等：保存路徑、拼接子路徑；`/` 在這裡不是除法。 |
| `absolute()`、`lexically_normal()` | 轉成絕對路徑並整理字面路徑；字面整理本身不驗證實際磁碟位置，仍需 Windows handle 檢查。 |
| `lexically_relative()` | state 保存相對位置、parser 計算離線相對連結。 |
| `parent_path()`／`filename()`／`extension()` | 取得父目錄、檔名與副檔名。 |
| `root_name()`／`root_path()`／`relative_path()`／`has_root_path()`／`has_relative_path()` | storage 檢查磁碟根、相對部分及是否帶根路徑。 |
| `create_directory(path, error_code)` | storage 逐層建立目錄，以 error_code 取得錯誤。 |
| `u8path()`／`u8string()`／`generic_u8string()`／`wstring()`／`native()`／`string()`／`c_str()` | 視使用場合轉成 UTF-8、統一 `/`、Windows 寬字串或原生 API 需要的形式。 |

### 17.6 編譯時各檔如何接起來

Makefile 收集 `src/*.cpp` 一起交給 g++；每個 `.cpp` 引用需要的 `.h`，最後連結成一個 executable。

- `-std=c++17`：使用 C++17。
- `-Iinclude`：讓 `#include "http.h"` 等能找到專案標頭。
- `-municode`：使用 Windows Unicode 入口 `wmain`。
- `-lws2_32`：連結 Winsock2。
- `-static -static-libgcc -static-libstdc++`：靜態連結使用的 MinGW runtime；作業系統 API 仍使用 Windows DLL。

`std::thread`、`std::filesystem` 是 C++ 標準工具；目前程式的實際網路與檔案操作採 Windows／Winsock，執行不需要 WSL。

<a id="review"></a>
## 18. 自我檢查與 Demo 問答

讀完第一遍後，先不看文件，用自己的話說明以下項目；卡住時回到右欄的位置。

| 檢查點 | 應掌握的內容／回看位置 |
|---|---|
| 一個網址如何變成磁碟上的檔案 | main → CLI／TaskSession → downloader 工作 → HTTP callback → FileDownload write／commit。 |
| 自行實作 HTTP 的證據 | `sendRequest()` 的 GET 字串、`readHeaders()`、三種 body framing；Winsock 只提供 TCP bytes。 |
| 一次 recv 為何不代表一個回應 | TCP 是 byte stream，可能分割或合併；Reader 保留 buffer 與 offset。 |
| 為何要 `.part` | 正式檔只在完整驗證後發布；失敗片段不能當成功檔。 |
| 深度 0 為何仍有圖片 | resources 同深度，a／area 導覽才加 1；看 expand。 |
| 多工如何遵守深度與上限 | 固定 N 個 worker、工作在鎖外執行、同層屏障、最小深度記錄。 |
| queue 空了為何仍可能沒結束 | active 工作還可能發現新 URL；要 waitIdle 後再檢查 manager pending。 |
| 重複 URL 與 redirect 如何避免重抓 | depths／completed、reservation、waiters 與 alias mapping。 |
| 只選 JPG 為何還接收 HTML | 需要 HTML／CSS 發現圖片；文件被排除輸出但仍完整探索。 |
| 大於 100KB 的邊界 | 嚴格大於 102400 bytes，等於門檻不符合。 |
| 為何 Resume 不必重抓首頁 | 保存原始 source 與檔案紀錄，驗證後從 source 重新解析。 |
| 續傳做到哪個粒度 | 已完成物件不重抓，未完成物件從頭下載；沒有 Range byte-level 續傳。 |
| Restart 如何避免刪錯東西 | manifest 路徑驗證、FileStamp、只清理本任務產物、不遞迴清空目錄。 |
| 為何最後才改寫 HTML | 所有成功結果與最小深度路徑確定後，才有可靠的離線 mapping。 |
| 完成容量與接收量為何不同 | 篩除／失敗流量、HTML 改寫、Resume 舊物件各有不同統計意義。 |
| 最重要的使用限制 | HTTP 靜態內容；無 TLS、無壓縮解碼、無 JS 執行；同步 DNS 取消有等待限制。 |

如果只想先快速掌握，先完成第 3 節第一遍與第 4 節下載追蹤，再對照第 15 節讀 downloader。其餘函式表可在遇到陌生名字時查閱，不必先背完整張表。
