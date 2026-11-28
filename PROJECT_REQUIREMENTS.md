# Computer Networks Term Project — Website Downloader

> 本文件為 Codex 開發規格。原始依據：project_115.pdf（第 1–2 頁）。「必須」代表作業明文要求或達成該要求所需的實作；「建議」代表本專案選擇，不是老師額外規定。

## 1. 專案目標與限制

使用 C++ 實作可下載網站供離線瀏覽的終端機程式。自行組合 HTTP Request、解析 HTTP Response，下載網頁及其資源，保存至指定目錄，並管理遞迴、進度、停止及恢復等功能。

- 公布：2026/11/16；繳交：2026/12/06 23:59 前。
- 禁止使用現成 HTTP 函式庫（例如 libcurl、Boost.Beast、WinHTTP、WinINet）；Winsock2 是 Socket API，可以用來自行處理 HTTP。
- 不加入題目未要求的功能，否則可能扣分甚至零分。
- 不需要 GUI、React、Django、資料庫、自建 Web Server、帳號系統或瀏覽器。
- 引用外部程式片段須在報告詳列來源，勿直接大量複製；遵守課程學術誠信規定。
- 必須繳交已編譯執行檔、程式及報告，壓縮成 ZIP 上傳 E-Learning，確認上傳成功。未參加實機展示及問答為零分。

## 2. 開發環境（本專案決策）

原始題目未指定 Linux、Windows、編譯器或 C++ 標準。採 Windows 11 + VS Code + MinGW-w64 g++（C++17），使用 Winsock2，輸出 downloader.exe。Demo 環境尚未確認，若助教要求 Linux，應另行移植 Socket 層並編譯。不要為此預先加入不必要的跨平台程式碼。

- 網路標頭：`<winsock2.h>`、`<ws2tcpip.h>`，若使用 windows.h，winsock2.h 應先 include。
- `WSAStartup(MAKEWORD(2,2), ...)` 初始化一次，所有 worker 結束後 `WSACleanup()`。
- `getaddrinfo`、`socket`、`connect`、`send`、`recv`、`closesocket`、`WSAGetLastError`；使用 `SOCKET`、`INVALID_SOCKET`、`SOCKET_ERROR`。
- 使用 RAII 或一致的清理流程，釋放 socket、addrinfo、檔案資源。
- g++ 連結參數 `-lws2_32` 放在來源或物件檔之後。C++ thread 支援需以實際工具鏈驗證。
- HTTP/1.1；第一版以 HTTP 為主。題目未明訂 HTTPS/TLS 支援，老師測試網址為 HTTP。遇到 HTTPS 應明確回報不支援，不可假裝成功。若老師確認須支援 HTTPS，再確認允許的純 TLS 函式庫，仍須自行處理 HTTP。

## 3. 評分與必須完成事項

### 基本功能（55 分）
- [ ] 兩種終端機輸入模式：命令列及互動模式（5）。兩者皆可設定 URL、輸出目錄及其他適用參數。
- [x] 可選擇遞迴下載深度，0 表示不遞迴（10）。
- [x] 可選擇是否下載外部網站內容（10）。
- [ ] 各物件資訊、進度、速度、預計剩餘時間（10）。
- [ ] 隨時更新整體統計：已下載檔案總數、總容量、時間等（10）。
- [ ] 可隨時停止，之後可繼續（成功物件不重抓）或重新下載（先刪除先前成功下載物件）（10）。

### 進階功能（15 分；每項 5 分，目標全部完成）
- [ ] 可同時下載多個檔案，使用者可設定同時下載數上限。
- [ ] 可篩選檔案類型，例如 JPG。
- [ ] 可設定檔案大小限制，例如大於 100 KB。

### 品質與報告（30 分）
- [ ] 程式可讀性：適當註解、縮排、命名（5）。
- [ ] 終端機介面與美觀（5）。
- [ ] 報告內容充實（15）、美觀（5）：封面含學號姓名、操作方式、架構功能與特殊技巧、參考資料。
- [ ] 編譯成功的執行檔、原始碼、報告；ZIP 繳交；實機 Demo 及問答。

## 4. 整體架構

單一 C++ executable，Frontend / Backend 為邏輯分層，不是兩個獨立程式或服務。

```mermaid
flowchart TD
    U[User] --> CLI[CLI / Interactive Input]
    CLI --> M[Download Manager]
    M --> Q[Task Queue / Worker Pool]
    Q --> H[HTTP Client / Winsock2]
    H <--> W[External Web Server]
    Q --> P[HTML / URL Parser]
    P --> M
    Q --> S[Local Storage / State]
    Q --> T[Progress / Statistics]
    T --> U
```

### 模組責任
| 模組 | 責任 |
|---|---|
| main | 初始化、取得 Config、啟動及結束任務 |
| CLI | 兩種模式、驗證參數、Resume/Restart 選擇 |
| HTTP | TCP 連線、Request、Response framing、串流資料 |
| Parser | URL 拆解、正規化、相對路徑解析、HTML/CSS 資源提取、離線連結改寫 |
| Downloader | BFS、去重、外站與深度限制、工作佇列、篩選、停止協調、多工 |
| Storage | 安全本機路徑、暫存檔、狀態保存/恢復、重新下載清理 |
| Progress | 各物件及全域統計、定期更新畫面 |

## 5. 建議目錄結構

```text
WebsiteDownloader/
├── PROJECT_REQUIREMENTS.md
├── include/
│   ├── common.h
│   ├── cli.h
│   ├── http.h
│   ├── parser.h
│   ├── downloader.h
│   ├── storage.h
│   └── progress.h
├── src/
│   ├── main.cpp
│   ├── cli.cpp
│   ├── http.cpp
│   ├── parser.cpp
│   ├── downloader.cpp
│   ├── storage.cpp
│   └── progress.cpp
├── tests/                 # 開發測試，不是新增產品功能
├── Makefile
├── README.md              # 編譯及操作說明
├── downloader.exe        # 實際編譯產生
└── report.pdf            # 建議格式，題目未指定 PDF
```

執行後的輸出目錄（範例）：
```text
output/
├── .download_state.txt
└── example.com/
    ├── index.html
    ├── about.html
    ├── images/logo.jpg
    └── css/style.css
```

不將使用者下載的網站、測試暫存檔或無關檔案打包繳交。目錄及函式名稱可依實作微調，但保持清楚分層。

## 6. 共用資料與介面（建議）

```cpp
struct Config {
    std::string url, outputDir;
    int maxDepth = 0;
    bool allowExternal = false;
    int maxThreads = 1;
    std::string fileType; // empty = all
    std::optional<std::uint64_t> minSize, maxSize;
};
struct DownloadTask {
    std::string url;
    int depth;
    bool isPage;
};
// Task 狀態：Pending / Running / Completed / Failed / Skipped
// ResponseMeta：statusCode, headers, contentType, optional contentLength, finalUrl
// DownloadStats：completedFiles, receivedBytes, elapsedTime, activeTasks, pendingTasks
```

建議函式：`parseArguments`, `interactiveInput`, `parseURL`, `resolveURL`, `extractLinks`, `rewriteLinks`, `connectServer`, `sendRequest`, `receiveResponse`, `downloadFile`, `startDownload`, `worker`, `saveState`, `loadState`, `clearDownloads`, `showProgress`, `showStatistics`。

先定義跨模組的輸入、輸出、錯誤處理及資料所有權；HTTP 模組不得依賴 CLI；透過 callback 將串流接收進度傳給管理層，不在 worker 直接任意印出畫面。

## 7. 使用者介面

命令列範例（PowerShell）：
```powershell
.\downloader.exe http://hsccl.mooo.com/index.htm .\output --depth 2 --external no --threads 4
.\downloader.exe http://example.com/ .\output --type jpg --min-size 100KB
.\downloader.exe
```

無參數時進入互動模式，逐項詢問 URL、輸出目錄、深度、外站、同時下載數、類型與大小限制；已有同一任務狀態時詢問 Resume 或 Restart。命令列可提供 `--resume` / `--restart`，互斥；未指定且有紀錄時詢問，不自動刪除。參數名稱為本專案決定。

驗證 URL、可寫入目錄、非負深度、正整數 thread 上限、大小範圍、選項衝突及未知參數。預設深度 0、不下載外站、單 worker、不篩選。KB 採 1024 bytes 並在操作說明明示；若大小條件為「大於」，採嚴格 > 比較，上限採明示規則。

## 8. 詳細執行流程

1. 初始化 Winsock，解析 CLI 或互動參數，驗證 Config。
2. 檢查輸出目錄與既有狀態。新任務初始化；Resume 載入原參數、待處理工作及已完成紀錄；Restart 僅刪除本任務管理的檔案再初始化。參數不一致不得悄悄恢復。
3. 將起始 URL（depth=0）放入 queue，標記已排程。
4. Worker 取出任務，檢查深度、外部網站、重複、已完成狀態。
5. 解析 host、port、path/query，建立 TCP 連線，發送 GET。
6. 接收並解析 HTTP header，檢查 status code、redirect、內容類型、大小限制。
7. 串流接收 body、更新進度；使用 .part 暫存檔，不把部分資料當作完整檔案。
8. 若為 HTML/CSS，解析資源及超連結。符合深度與外站規則的新 URL 加入 queue；篩選時即使 HTML 不保存，也須能用於發現目標資源。
9. 完整且符合篩選的物件寫入正式路徑，更新完成紀錄。失敗/排除需有明確狀態，不算成功。
10. 當 queue 為空且沒有進行中的 worker，代表沒有新工作可產生，才結束下載。
11. 依成功下載的 URL-to-local-path mapping 改寫 HTML/CSS 連結；顯示最終統計，保存狀態，釋放資源。
12. Ctrl+C 隨時可要求停止：停止派發新任務，讓進行中操作在有限時間內取消或安全結束，將未完成任務保留供下次使用，保存狀態後退出。

## 9. HTTP / TCP 實作細節

請求範例（每行使用 CRLF，末尾空行）：
```http
GET /index.htm HTTP/1.1
Host: hsccl.mooo.com
Connection: close
Accept-Encoding: identity

```

- `getaddrinfo` 解析 DNS；逐一嘗試可用位址；HTTP 預設 port 80，Host header 包含必要的非預設 port。
- `send` 可能只傳送部分資料，必須迴圈直到完整傳送或失敗。
- `recv` 不等於一個完整 Response，header 可能分段，header 結尾後同一批 buffer 可能已包含 body。
- 使用 `\r\n\r\n` 分離 header 與 body，header name 不區分大小寫；限制 header 大小，處理格式錯誤。
- 解析 status code、Content-Type、Content-Length、Transfer-Encoding、Location、Content-Encoding。
- Body framing：正確解碼 chunked（含 chunk size、CRLF、最後 0 chunk 及 trailer）；有 Content-Length 時確認接收量相符；無長度且非 chunked 時依正常 connection close 判定。截斷或 framing 錯誤不可標記成功。處理無 body 的狀態及暫時性 1xx；不接受有歧義的 framing。
- 處理常見 3xx redirect，解析相對 Location，限制跳轉次數並重新檢查外站政策；4xx/5xx 記錄失敗。
- 請求 identity；若收到未支援的 Content-Encoding，不要將壓縮資料當 HTML 解析。
- 二進位檔案以 binary mode 寫入；不得使用 strlen 計算圖片資料長度。
- 設定連線與接收 timeout；停止時不得因阻塞 socket 無限等待（可採非阻塞 connect/select 及短接收 timeout，DNS 阻塞限制須如實記錄）。
- 第一版每個物件獨立連線，不必實作 persistent connection、HTTP/2、HTTP/3 或 Range 續傳。

## 10. URL、HTML 與遞迴規則

- 支援 absolute URL、`//host/path`、`/path`、相對路徑、`.`、`..`、query；fragment 不傳送至 HTTP server，改寫時保留適用 fragment。
- 正規化 scheme、host、預設 port、路徑；不要任意合併不同 query 或改變大小寫敏感路徑。去重使用正規化 URL。
- 以起始 URL 的 host 作為站內判斷（本專案建議，題目未定義子網域/port）；子網域預設視為外站。外站禁止時也要檢查 redirect 與 CSS 資源。
- 支援 HTML 的 a[href]、img[src]、link[href]（stylesheet）、script[src] 等常見靜態資源，處理引號、大小寫、HTML entity、base href；CSS 的 url()、@import；可使用自行撰寫的簡單 tokenizer，不依賴脆弱的單一 regex 假裝支援所有 HTML。
- 排除 mailto、javascript、data 等非 HTTP 網路下載連結；不要執行 JavaScript 或建立瀏覽器引擎。
- 建議深度定義：起始 HTML depth=0；其顯示所需資源同深度；超連結指向的新頁 depth+1。Depth=0 不追蹤其他網頁，但下載當前頁面必要資源。老師未明訂資源深度，Demo 前可確認。
- BFS queue 管理深度；多工版本需防止較深路徑先發現 URL 而使較淺路徑的後續連結被漏掉。可採逐層屏障或紀錄 URL 最小深度並重新展開已取得的 HTML（不重抓已完成檔）。
- 以 thread-safe 的已排程/已完成紀錄避免循環連結、重複工作；redirect alias 亦需處理。
- 只保證已下載且支援的靜態網站可離線瀏覽；依賴伺服器或 JS 動態載入的內容不保證完整。

## 11. 本機檔案管理及離線瀏覽

- 保留 host/path 目錄結構，根路徑及目錄 URL 對應 index.html；不同 port、query、大小寫碰撞須分配不同安全檔名。
- Windows 檔名需處理非法字元、保留名稱、尾端空白/點、大小寫不敏感碰撞；不得讓遠端 URL 造成路徑穿越、絕對路徑覆寫或透過 reparse point 寫出輸出範圍。
- 維護 URL 到本機路徑 mapping；成功下載後才把指向該物件的 HTML/CSS 連結改寫為相對路徑（使用 /），未下載連結不可假裝有本機檔。
- 保留可供 Resume 再解析/改寫的原始連結資訊，避免重複改寫破壞 HTML；可用狀態資料或原始暫存設計。
- .part 檔完整驗證後 rename，處理 Windows rename/覆寫差異；寫入失敗不標完成。
- Restart 僅刪除 state manifest 記載的本任務產物及暫存檔，禁止直接遞迴清空任意使用者目錄。

## 12. 停止、Resume、Restart

狀態檔至少保存：版本、Config、起始 URL、每個 URL 的深度、狀態、映射路徑、已完成大小、待處理 queue、必要的已解析連結/展開狀態、統計資料。可使用具 escaping 的文字格式，不需資料庫。

- 狀態更新採鎖與暫存後安全替換，避免中途停止產生破損紀錄；檔案與紀錄不一致時恢復時須驗證。
- Ctrl+C handler 只設定安全的停止旗標或通知，不在 handler 裡做複雜 I/O、鎖操作或 join。主流程執行保存與清理。
- Resume 跳過成功完成且本機檔案有效的物件；Running/未完成恢復為 Pending。已下載 HTML 可從本機重新解析，不必再向網站請求。
- 題目沒有要求 byte-level 斷點續傳，未完成物件可以從頭下載。
- Restart 清除先前成功檔案及任務暫存，重置 queue、計數及狀態。

## 13. 多工下載與統計

- 固定 N 個 Worker Threads，N 由使用者設定；共用 queue 使用 mutex + condition_variable，停止旗標使用 atomic 或適合 Windows 控制事件的同步機制。
- active worker/下載數不得超過 N；queue 暫時為空不能立即判定結束，需同時確認沒有正在處理、可能發現新 URL 的 worker。
- 不持有 queue mutex 執行網路 I/O；共用 map、state、stats 皆需同步；停止時喚醒等待中的 worker 並 join。
- 每個物件顯示 URL/檔名、已接收 bytes、總大小（若已知）、百分比、速度、ETA、狀態。
- progress = received / total * 100%；speed = received / elapsed seconds；ETA = (total - received) / speed。未知長度或速度為零顯示 N/A，處理零長度檔案。
- 整體顯示完成檔案數、下載總 bytes、elapsed time（steady_clock）、可選擇顯示目前 active/pending 數及總速度。明確區分接收流量與已完成檔案容量，不重複加總 Resume 的資料。
- 建議單一顯示執行緒每 250–500ms 刷新 snapshot，避免多個 worker 混亂輸出。ANSI 無法使用時退回一般文字顯示。

## 14. 篩選規則

- 類型：以 Content-Type 為主要判斷，副檔名作輔助；jpg/jpeg 視為相同類型。HTML/CSS 即使不符合輸出類型，也可為資源發現而取得並解析，但不作為篩選後的完成檔案保存。
- 大小：Content-Length 可用時先判斷，不符合的非導航資源可直接停止接收；chunked 或未知大小則串流計數，最終確認是否符合。超過上限可以停止保存，但若是探索所需的 HTML/CSS 仍須正確處理。
- 類型與大小條件同時設定時取 AND。被篩掉的檔案記為 Skipped，不當成下載成功。

## 15. 建置方式

建議 Makefile（命令列必須使用 tab；需安裝可用的 GNU make 或 mingw32-make）：
```makefile
CXX := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -O2 -Iinclude
SRC := $(wildcard src/*.cpp)
TARGET := downloader.exe

$(TARGET): $(SRC) $(wildcard include/*.h)
	$(CXX) $(CXXFLAGS) $(SRC) -o $(TARGET) -lws2_32
```

PowerShell 亦可直接編譯：
```powershell
$src = (Get-ChildItem src\*.cpp).FullName
g++ -std=c++17 -Wall -Wextra -O2 -Iinclude $src -o downloader.exe -lws2_32
```

以上為建議指令，實際依安裝的 MinGW 工具鏈調整；不得宣稱尚未執行的編譯或測試已通過。

## 16. 開發順序與驗收

| 階段 | 開發內容 | 驗收條件 |
|---|---|---|
| 1 | Config、基本目錄、Winsock TCP/HTTP | 單一 HTML/圖片完整下載，二進位內容正確 |
| 2 | URL、HTML/CSS parser、storage | 頁面資源下載，斷網可開啟靜態頁面 |
| 3 | BFS、去重、深度、外站 | 0/1/2 深度符合規則，循環不重抓，外站開關有效 |
| 4 | CLI、Progress | 兩模式等效，每個檔案與全域統計正確 |
| 5 | 停止、狀態管理 | Ctrl+C 後可恢復，已完成不重抓，Restart 正確清理 |
| 6 | Thread Pool、類型/大小篩選 | N=1/2/4 皆正確，同時下載不超限，篩選邊界正確 |
| 7 | 整合、測試、文件 | 編譯執行檔、功能驗收、報告與 Demo 操作步驟 |

### 測試案例（全部應實際執行並記錄）
- 老師指定 `http://hsccl.mooo.com/index.htm`；另選其他有權下載的 HTTP 網站，不硬編碼測試網站。測試網址當前可用性尚未驗證。
- 可另以本機測試 HTTP server/fixture 重現情境；它只是測試工具，不是產品架構。
- HTML、JPG、PNG、CSS、相對路徑、跨目錄連結、循環連結、不同 query、redirect、外站資源、深度 0/1/2。
- HTTP header 分段、body 分段、chunked、未知大小、404、連線失敗、截斷 Response、空檔案。
- 類型 JPG-only、大小門檻以下/等於/以上、兩條件並用。
- 慢速/大檔案檢查進度速度 ETA；多 worker 檢查上限、去重、結束條件。
- 下載中 Ctrl+C，重開 Resume，透過測試 server request log 確認完成物件未再被請求；Restart 確認重新請求且不刪除無關檔案。
- Windows 路徑含空格、非法 URL 路徑、安全碰撞處理；斷開網路後瀏覽本機頁面。

## 17. Codex 執行指示

1. 先檢查目前 repository、工具鏈與既有檔案，不覆寫無關程式。
2. 以本文件與原始 PDF 為準；若衝突，以 PDF 明文要求為優先。不要自行增加功能。
3. 按階段實作，先完成 HTTP、Parser、Storage，再整合任務管理與 UI；最終目標包含全部進階功能。
4. 保持 C++ 可讀性，適當繁中註解，避免過度抽象或將所有功能塞進 main.cpp。
5. 每階段編譯及測試；保留測試結果、尚未完成事項及限制。不要把 mock、TODO 或未測試功能當成完成。
6. 交付 README、Makefile、原始碼及實際可執行的 downloader.exe；若環境無法編譯，明確回報原因與重現指令。
7. 報告需由組員依實際成果完成，附來源與測試結果。所有組員需能解釋 HTTP、遞迴、同步、Resume、離線路徑的運作。

## 18. 尚待確認（不阻礙 Windows 基礎開發）

- Demo 電腦是否允許 Windows executable。
- 是否要求 HTTPS 及允許何種 TLS 函式庫。
- 老師對 depth=0 的頁面資源、外部網站 host/子網域、篩選與離線瀏覽關係的精確定義。本文已提出合理預設，但不是老師明文規定。
- 報告檔案格式及是否有額外課堂公告。
