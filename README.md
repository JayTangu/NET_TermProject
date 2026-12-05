# Website Downloader

依 `project_115.pdf` 與 `PROJECT_REQUIREMENTS.md` 實作，衝突時以 PDF 為準。產品功能限於題目要求及使用者指定的深度資料夾整理。目前完成並測試 **第 1–6 階段**，包含三項進階功能；第 7 階段的最終整理、報告及繳交作業仍未完成。

要理解原始碼，請先看 [程式導讀 CODE_WALKTHROUGH.md](CODE_WALKTHROUGH.md)：包含模組角色、閱讀順序、完整下載追蹤、逐檔函式與 API 索引，以及停止／恢復與多工說明。

## 使用方式

專案已有實際編譯的 `downloader.exe`，在專案目錄開啟 PowerShell 即可執行：

```powershell
.\downloader.exe http://hsccl.mooo.com/index.htm .\my_downloads --depth 2 --external no --threads 4
```

一次執行就會依**各物件實際的最小下載深度**保存：深度 0 直接放在 `my_downloads` 根層（保留 host/path 結構），深度 1 放在 `my_downloads/depth_1`，深度 2 放在 `my_downloads/depth_2`。不建立 `depth_0`，也不必分別執行三次。`--depth 2` 仍代表最多跟隨兩層一般超連結。

- `--depth N`：非負整數（int 範圍），預設 0。
- `--external yes|no`：是否下載不同 host 的內容，預設 no。
- `--threads N`：最多同時下載 N 個物件，必須為正整數，預設 1。
- `--type EXT`：單一副檔名類型，例如 jpg；不分大小寫，可帶開頭的點，jpg/jpeg 等效。省略或 all 表示全部。
- `--min-size SIZE`：檔案須嚴格大於此值；`--max-size SIZE`：須小於或等於此值。省略表示不限。
- `--resume`：繼續同一任務；驗證並跳過已完成物件，未完成／失敗物件從頭下載。
- `--restart`：先清除狀態檔記錄且驗證屬於本任務的檔案，再從頭下載；不遞迴清空輸出目錄。
- 選項可交換順序，重複、缺少值、無效值及未知選項會回報錯誤。
- 同一 URL 只保存在最淺層，各層頁面共用的資源不重複保存。原稿備份放在對應層的 `.download_sources`。
- 已有任務且未指定模式時，會詢問輸入 `resume` 或 `restart`，不會自動刪除。兩個選項互斥；URL 必須相同，明確指定的深度、外站、同時下載數與篩選設定也必須符合紀錄。省略設定時載入原值；更換任務設定請使用新的輸出目錄。

無參數進入互動模式，功能與目前的命令列選項相同：

```powershell
.\downloader.exe
# HTTP URL: http://hsccl.mooo.com/index.htm
# Output directory: .\my_interactive_downloads
# Recursion depth [0]: 2
# Download external hosts? [no] (yes/no): no
# Maximum simultaneous downloads [1]: 4
# File type [all] (example jpg): all
# Minimum size, exclusive [none] (example 100KB):
# Maximum size, inclusive [none]:
```

新任務的選項輸入空白時採預設值；既有任務則載入原設定。執行中可按 Ctrl+C 要求停止，程式會保存工作紀錄並清除當下未完成的 `.part`，保留成功物件供 Resume 使用。

深度不限於 2，`--depth 3` 已完成本機與老師網站驗收。建立新任務、停止後恢復、從頭重抓的例子：

```powershell
.\downloader.exe http://hsccl.mooo.com/index.htm .\my_depth3 --depth 3 --external no
# 下載中按 Ctrl+C，之後繼續（省略的選項會載入原本的 depth 3 / external no）
.\downloader.exe http://hsccl.mooo.com/index.htm .\my_depth3 --resume
# 如需從頭重新下載同一任務
.\downloader.exe http://hsccl.mooo.com/index.htm .\my_depth3 --restart
```

舊版本沒有 `.download_state.txt` 的網站資料無法可靠恢復，也不能使用 Restart 自動清理；請使用新的輸出目錄。既有 `output`、`new_downloads` 保留原樣。

## 已整理好的範例

```text
output/
├── .download_sources/       # 深度 0 改寫前原稿
├── h_hsccl.mooo.com/        # 深度 0：入口頁與兩張圖示，共 3 個物件
├── depth_1/                 # 深度 1：images.htm、docs.htm，共 2 個物件
│   ├── .download_sources/
│   └── h_hsccl.mooo.com/
└── depth_2/                 # 深度 2：六個分類頁與三張風景圖，共 9 個物件
    ├── .download_sources/
    └── h_hsccl.mooo.com/
```

這是一個最大深度為 2 的任務，入口頁本身仍屬深度 0，可直接開啟：

```powershell
Start-Process .\output\h_hsccl.mooo.com\f_index~f6beb155d290e60e5.htm
```

`output` 與 `new_downloads` 已以新格式重建。舊格式的目錄完整備份在 `.previous_layout/output`、`.previous_layout/new_downloads`，搬移前後已核對檔案 SHA-256；紀錄見 [results-depth-migration.txt](tests/results-depth-migration.txt)。備份與下載網站都不納入繳交 ZIP。較早測試紀錄中的路徑代表當時的格式。

完成後也可依終端機最後的 `Saved:` 找到入口頁。`.download_sources` 是程式原稿備份，不是離線瀏覽的入口。打包繳交時排除 `output`、其他下載目錄及 Python cache。

## 第 4 階段：即時進度與統計

畫面由單一顯示執行緒每 **300ms** 更新；下載 worker 只更新受 mutex 保護的資料，不直接輸出。第 6 階段已加入使用者可設定上限的多檔同時下載。

每個物件顯示 URL、深度、檔名、HTTP 狀態、Content-Type、狀態、接收 bytes／總大小、百分比、速度及 ETA。redirect 顯示最終 URL，失敗或排除會顯示原因。

| 欄位 | 計算／意義 |
| --- | --- |
| Progress | 已接收 body bytes ÷ Content-Length × 100%；未知長度為 N/A |
| Speed | 已接收 body bytes ÷ 此物件經過時間，單位 B/s；物件完成後固定 |
| ETA | 剩餘 bytes ÷ 速度，單位秒；未知長度、未有速度或失敗時為 N/A |
| 空檔 | 完成後為 0/0、100%、0 B/s、ETA 0 秒，不除以零 |
| Completed files | 已完整保存的實際下載檔案數，不重複計入 alias |
| Saved bytes | 完成檔案的本機容量；HTML／CSS 改寫後同步更新 |
| Received bytes | 本次接收的 body bytes，包含失敗物件已收到的部分，不含 header／chunk framing |
| Elapsed／overall speed | 整個任務的 steady_clock 時間與平均 body 接收速度 |
| Active／pending／errors／skipped | 目前活動、待處理、失敗及排除物件數 |

Windows console 支援 ANSI 時會刷新畫面並在結束時恢復游標與 console mode。輸出到 pipe／檔案或 ANSI 不可用時改用一般文字，定期輸出 `OVERALL`，並列出狀態改變的物件。任務結束會留下各物件的最後資訊與整體結果。

狀態包括 Pending、Connecting、Downloading、Completed、Failed、Skipped、Reused、Cancelled。部分資料與被排除物件不算成功下載；原稿備份不計入網站檔案數與容量。網站物件會持續被發現，故不虛構整站總百分比或整站 ETA。

Resume 會將驗證成功的舊檔案顯示為 `Restored (no HTTP request)`，仍計入完成數與保存容量，但不重複加入本次 `Received bytes` 或接收速度。`Elapsed seconds`／OVERALL elapsed 延續任務時間；`This run seconds` 是本次啟動耗時。

成功回傳 0；根頁、子物件或離線改寫失敗回傳 1；取消回傳 2。子物件失敗仍繼續處理其他工作，最後回報失敗原因。

## 深度、外站與離線連結

- 起始頁深度 0；圖片、CSS、script、frame 等必要資源維持同深度，CSS import 也不增加深度。a/area 超連結指向的物件加 1，包括 PDF／Word 等文件。
- 使用分層 FIFO/BFS，先處理較淺層與該層資源。URL 記錄最小深度；較淺路徑可重新展開已解析文件，不重抓完成檔案。
- 依最小深度選擇保存位置，必要時安全移動本次完成的檔案；確認所有位置後才統一改寫相對連結。較深頁面可引用根層資源，也可連回較淺頁面，無須複製檔案。
- 去重保留 query、排除 fragment；循環與 redirect alias 不重複下載已完成物件。
- 外站依起始 host 判斷，不同 port 屬同 host，子網域屬外站。普通頁面、HTML／CSS 資源及每一次 redirect 均套用外站開關。
- 只有成功下載的 URL 會改寫為本機相對路徑，並保留 fragment。超出深度、失敗或排除的目標仍為線上 URL；不代表每個超連結都可離線開啟。
- 支援常見 HTML 引用、base href、常用 named/numeric entity、srcset、行內 CSS、CSS url/import 及 URL escape。改寫前保留原稿，Resume 從狀態檔原稿重新解析／改寫，不重新向網站下載成功的 HTML／CSS。
- host/path 使用 Windows 安全編碼與 URL 識別碼；處理非法字元、保留名稱及大小寫差異。碰撞／既有目的檔會拒絕覆寫，並拒絕 reparse point。先寫 `.part`，完整驗證後才發布正式檔；改寫只可替換本次建立且 file identity 相符的檔案。

## 第 5 階段：狀態、停止、恢復與清理

- 輸出根目錄的 `.download_state.txt` 保存版本、原參數、每個 URL 的狀態／最小深度、redirect alias、相對檔案路徑、大小、檔案 identity／內容指紋、HTML／CSS 原稿、待處理寫入、累積時間及接收量。待處理工作由記錄重建，完成文件可重新展開連結。
- 每個重要步驟以暫存檔寫入、FlushFileBuffers，再原子替換狀態檔。狀態保存失敗就中止下載，不繼續產生未追蹤的正式檔案；`.download_lock` 防止兩個程序同時修改相同輸出目錄，程序結束時由 Windows 移除。
- Ctrl+C handler 只設停止旗標，主流程保存狀態、清理暫存及結束顯示執行緒。已登記的 `.part` 在異常終止後也可驗證 identity 並清理，未完成物件重新下載，不實作 byte-level Range 續傳。
- Resume 驗證已完成檔案。缺少的物件會重新排程；被修改／替換的檔案會明確回報並保留，不直接覆寫。HTML 原稿另保存在 manifest，因此即使 `.original` 備份遺失，仍可解析已完成頁面而不重抓。
- 記錄寫入及 rename 的完成點，可處理正式檔已 rename、manifest 還未更新的狀態。Restart 完整驗證檔案後，先記錄重新下載意圖再清理；途中異常結束，下次會完成同一個 Restart。
- 清理只處理 URL／深度計算位置與 manifest 符合、且 identity／指紋驗證通過的產物。未知檔案、無關筆記、被替換的檔案及 reparse point 不會被刪除；不刪除整個資料夾。參數衝突、損壞的 state 或不安全路徑會停止處理。

新的實站範例在 `depth3_demo`：總共 41 個網站物件，根層 3、depth_1 2、depth_2 9、depth_3 27。可直接開啟入口頁：

```powershell
Start-Process .\depth3_demo\h_hsccl.mooo.com\f_index~f6beb155d290e60e5.htm
```

## 第 6 階段：多工與類型／大小篩選

```powershell
# 最多同時下載四個物件，深度三層
.\downloader.exe http://hsccl.mooo.com/index.htm .\my_parallel --depth 3 --external no --threads 4
# 只保存 JPG，且大小嚴格大於 100KB
.\downloader.exe http://hsccl.mooo.com/index.htm .\my_jpg --depth 3 --threads 4 --type jpg --min-size 100KB
# 繼續同一個篩選任務；省略的參數會從狀態檔載入
.\downloader.exe http://hsccl.mooo.com/index.htm .\my_jpg --resume
```

- 固定 N 個 worker，以 mutex／condition_variable 管理工作。同層任務與其新資源都結束後，才開始較深層；queue 暫時為空不會提前結束。網路 I/O 不持有管理鎖，畫面與 manifest 的共用資料均有同步。
- 多個 redirect 指向同一個下載中目標時，移交 alias 並共用結果，不重抓、不讓 worker 互相阻塞等待。偵測單一或跨 worker 的 redirect 循環；失敗目標會通知其等待者。
- 類型以已知 Content-Type 為主，無法對應時以 URL 副檔名輔助。依 HTTP metadata 篩選，不增加檔案內容辨識功能。老師網站 landscape1.jpg 回傳 image/jpeg，但實際 bytes 為 PNG；本程式依題目採用的 Content-Type 規則保存它，沒有改動原始內容。
- 大小接受非負整數及 B／KB／MB／GB，大小寫不拘，省略單位為 bytes；KB=1024 bytes。下限為嚴格 `>`，上限為 `<=`；同時設定時下限須小於上限。類型、下限與上限取 AND。
- 非 HTML／CSS 物件若已知長度或類型不符，可在 header 後停止接收；未知長度／chunked 會計數，超過上限便清除暫存，完整接收後再確認下限。篩掉的物件顯示 Skipped，不算完成數或保存容量。
- HTML／CSS 即使篩掉也會完整接收、解析並探索資源／下一層頁面，仍遵守深度與外站限制。原稿只作為工作狀態保存，不產生假成功的網站檔；截斷的探索文件仍是失敗。只有成功保存的物件會進入離線連結 mapping。
- 若入口頁被篩掉，最後顯示 `Entry object excluded by filters.`，不顯示不存在的 Saved 路徑。JPG-only 結果是符合條件的圖片集合，沒有可離線開啟的 HTML 入口。
- 篩選條件、同時下載數及已探索的篩除結果都寫入版本 2 狀態檔。Resume 不重抓已探索的 HTML／CSS；仍能找回遺失的目標檔。可讀取第 5 階段的版本 1 狀態檔，預設單 worker、無篩選，儲存時更新版本。

實站範例：`phase6_demo` 是四個 worker、深度 3 的完整網站，共 41 個物件；`phase6_jpg_demo` 套用 JPG 與大於 100KB 的條件，共 15 個物件。深度 0 仍直接位於輸出根層，其他檔案按實際最小深度放入 depth_N。

## 編譯環境與架構

已驗證 Windows x64、MinGW-w64 g++ 14.2.0、C++17、Winsock2、mingw32-make 與 Python 3.12。HTTP Request／Response 自行產生及解析，未使用 libcurl、WinHTTP、WinINet 等 HTTP 函式庫，也未使用 Linux API。

```powershell
mingw32-make
# 或直接編譯
$sources = (Get-ChildItem src\*.cpp).FullName
g++ -std=c++17 -Wall -Wextra -Wpedantic -O2 -Iinclude $sources -o downloader.exe -municode -static -static-libgcc -static-libstdc++ -lws2_32
```

`-municode` 用於 Unicode wmain；`-lws2_32` 位於來源之後。已實際編譯 executable，包含顯示執行緒所需 runtime；objdump 確認只依賴 Windows Kernel32、UCRT、Winsock2 DLL，無額外 MinGW runtime DLL。

| 模組 | 責任 |
| --- | --- |
| main／cli | 雙模式參數、Resume／Restart 選擇、Winsock 初始化、停止旗標、顯示生命週期 |
| http | nonblocking TCP、手寫 GET、header、Content-Length／chunked／正常關線 framing、redirect 與 timeout |
| parser | URL、HTML／CSS tokenizer、資源／超連結提取、離線改寫 |
| downloader | 分層 BFS、最小深度、去重、外站政策、下載及改寫協調 |
| worker_pool／filter | 固定 worker、等待所有工作結束、類型與大小條件 |
| storage | 安全路徑、二進位寫入、暫存／原稿與本任務檔案保護 |
| state | 狀態序列化、參數驗證、工作恢復、寫入完成點與 Restart 清理協調 |
| progress | thread-safe snapshot、每物件指標、整體統計與單一顯示執行緒 |
| tests | 開發 fixtures／驗收，非產品 Web Server 或額外產品功能 |

## 已執行的測試

日期：2026-11-27（Asia/Taipei）。

```powershell
mingw32-make test
```

| 測試 | 通過數 | 紀錄 |
| --- | --- | --- |
| 第 1 階段及回歸 | 54 | [results-phase1.txt](tests/results-phase1.txt) |
| 第 2 階段及回歸 | 33 | [results-phase2.txt](tests/results-phase2.txt) |
| 第 3 階段及回歸 | 30 | [results-phase3.txt](tests/results-phase3.txt) |
| 第 4 階段 | 16 | [results-phase4.txt](tests/results-phase4.txt) |
| 第 5 階段 | 30 | [results-phase5.txt](tests/results-phase5.txt) |
| 第 6 階段 | 50 | [results-phase6.txt](tests/results-phase6.txt) |
| **合計** | **213** | 全部通過，沒有 skipped |

第 4 階段以慢速 fixture 驗證下載結束前已有多次進度、百分比／速度／ETA 計算、未知長度與 chunked、空檔、等待 header、截斷、失敗流量、即時容量、alias 去重、排除狀態、互動模式及不同深度資料夾。另實際建立隱藏的 Windows console buffer 驗證 ANSI 畫面、console mode 與游標恢復，紀錄在 [results-progress-console.txt](tests/results-progress-console.txt)。取消測試確認顯示執行緒會結束，未完成資料不算已保存容量。

實際深度分流的測試另核對：一次任務產生各層、深度 0 不建立資料夾、深度 1 不提前建立 depth_2、較深頁面引用較淺共用圖片／CSS、跨層返回連結、原稿位置，以及移動完成檔案後仍可改寫且不覆寫既有或被替換的檔案。

第 5 階段以 request log 證明 Ctrl+Break／強制終止後的 Resume 不重抓成功物件、完整 Resume 不發 request、只有遺失／失敗物件重抓、Restart 重新請求全部物件而保留無關檔案。亦涵蓋深度 3、模式互斥、雙模式選擇、設定衝突、原稿遺失、quote／換行／NUL、損壞／路徑穿越 state、junction、同時開啟鎖、rename 後恢復及中斷 Restart。

第 6 階段實測 N=1／2／4 的並行數確實達到且不超過上限，涵蓋延遲資源發現、redirect 共用／移交、兩個及三個 worker 的循環、失敗通知、最小深度、JPG-only、MIME 優先、100KB 下限與上限邊界（Content-Length／chunked／正常關線三種 framing）、AND、空檔、探索文件超限與截斷、互動參數、設定衝突、版本 1 恢復，以及四個 worker 同時取消／強制終止後的 Resume。

最後編譯無警告，紀錄：[results-phase6-build.txt](tests/results-phase6-build.txt)。另將四種 redirect 競爭情境各重複 20 次，共 80 次全部通過，紀錄：[results-phase6-redirect-stress.txt](tests/results-phase6-redirect-stress.txt)；這些重複測試未加入上表 213 個案例的合計。

老師網站四個 worker 的 41 個完整檔案逐一比對 SHA-256，與先前單工深度 3 結果一致；JPG 加上大於 100KB 精確保存 15 個符合條件的物件。兩個任務的完整 Resume 都是零接收量。紀錄：[results-phase6-remote.txt](tests/results-phase6-remote.txt)，可用 `python tests/check_phase6_remote.py` 重現（需網路，會重新下載上述兩個階段六範例）。

最新老師網站深度 3 實測完成 41 個物件、無失敗，PDF／Office 檔頭核對正確。重開 Resume，完成數仍為 41、本次接收量 0，最後 executable 在網路受限的沙箱內 Resume 也成功。紀錄：[results-phase5-remote.txt](tests/results-phase5-remote.txt)。

先前實站的最大深度 0／1／2 分別完成 3／5／14 個物件，歷史紀錄在 [results-phase4-remote.txt](tests/results-phase4-remote.txt)。最新實站驗收以各一次 `--depth 2` 重建 `output` 與 `new_downloads`，兩者都是根層 3、depth_1 2、depth_2 9 個物件，沒有 depth_0；13 個跨層與同層 a/img 引用都指向存在檔案，且沒有 `.part` 殘留。紀錄見 [results-actual-depth-remote.txt](tests/results-actual-depth-remote.txt)。

先前離線瀏覽以 Edge headless、封鎖 DNS，且本機 fixture server 關閉後執行，確認圖片、主 CSS、import CSS 與外部 JS 載入。紀錄：[results-offline-browser.txt](tests/results-offline-browser.txt)，截圖：[offline-teacher.png](tests/offline-teacher.png)。可用 `python tests/check_offline_browser.py` 重現（需 Edge 與現有 output 根層入口頁；受限環境可能須在沙箱外執行）。

最新離線驗收以封鎖 DNS 的 Edge 沿本機連結從根層首頁開啟 depth_1 的 images 頁，再開啟 depth_2 的 landscapes 頁，確認三張風景圖正常顯示。紀錄：[results-actual-depth-browser.txt](tests/results-actual-depth-browser.txt)，截圖：[offline-actual-depth.png](tests/offline-actual-depth.png)。

SHA-256 比對過下載的 HTML／PNG／二進位 fixture；PNG fixture 另驗證 CRC 及解壓縮。宣告為 JPG 的任意二進位 fixture 驗證的是二進位保存，不宣稱 JPEG 解碼。doc_icon.png 另與直接下載的圖片 SHA-256 比對一致。原始 HTTP、parser、storage、深度與外站測試紀錄仍保留在 tests。

## 開發進度與限制

| MD 階段 | 狀態 |
| --- | --- |
| 1：Winsock／HTTP | 完成並測試 |
| 2：URL、HTML／CSS、storage、離線資源 | 完成並測試 |
| 3：BFS、去重、深度、外站 | 完成並測試 |
| 4：雙模式及即時進度／統計 | 完成並測試 |
| 5：停止、manifest、Resume／Restart | 完成並測試 |
| 6：同時下載數、類型／大小篩選 | 三項皆完成並測試 |
| 7：最終整合、報告、ZIP、實機展示 | 未完成；已有 executable、README 與階段測試 |

下一階段為第 7 階段：最終整合驗收、報告、Demo 操作步驟與繳交整理。尚未製作報告或繳交 ZIP，不宣稱整份作業已完成。

目前不支援 HTTPS／TLS、壓縮內容或 JavaScript 動態抓取；遇到未支援的傳輸／編碼會明確回報。只有已下載且支援的靜態內容可保證離線使用。HTML／CSS 為簡單 tokenizer，不包含完整瀏覽器錯誤修復、完整 named entity 表或 escaped CSS function 名稱；非 ASCII URL 以原始 bytes percent-encode，尚未轉換 Big5 等舊編碼 URL。

僅支援一般 Windows 本機磁碟路徑；超過 MAX_PATH 或 segment 過長會失敗而不截短檔名。連線／送出 timeout 為 10／15 秒，接收每次等待為 15 秒，socket 每 100ms 檢查取消；同步 getaddrinfo 的 OS DNS 等待不受上述 timeout 控制。強制終止或斷電可能留下暫存檔；有 identity 記錄的 `.part` 可恢復處理，未登記的同名暫存檔會保守拒絕覆寫，不任意刪除。舊版無 manifest 的下載與其他任務不可混用。

## 規格及來源

- 老師原始題目：`project_115.pdf` 第 1–2 頁，已完整核對。
- 開發規格與分階段流程：`PROJECT_REQUIREMENTS.md`。
- 未複製外部程式碼；最終報告應依實際後續引用補齊資料來源、組員學號姓名、架構與驗收結果。尚未製作報告，不宣稱可直接繳交完整作業。
