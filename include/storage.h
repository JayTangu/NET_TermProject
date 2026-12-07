#pragma once
#include "parser.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <functional>
#include <optional>

enum class StoredFile { Content, Original };

struct FileStamp {
    std::uint64_t size = 0, hash = 14695981039346656037ULL;
    std::uint32_t volume = 0, indexHigh = 0, indexLow = 0;
};
// 比較 volume、file index；要求內容檢查時再比較大小與指紋。
bool sameFile(const FileStamp& a, const FileStamp& b, bool checkContent = true);
// 純粹計算正式檔或 .download_sources/...original 的絕對路徑。
std::filesystem::path storedPath(const std::filesystem::path& directory, const Url& url,
                                 const std::string& contentType, StoredFile role = StoredFile::Content);

// 狀態檔與其他 task 產物共用安全路徑檢查；lock 避免兩個程序同時修改一個任務。
class StateFile {
public:
    // 保護輸出根目錄並取得獨占任務鎖，避免兩個程序同時改寫同一任務。
    explicit StateFile(const std::filesystem::path& outputDir);
    // 釋放任務鎖與目錄保護 handles；鎖檔由 Windows 在關閉時移除。
    ~StateFile();
    // 判斷 .download_state.txt 是否存在。
    bool exists() const;
    // 記住目前狀態檔 stamp，再讀取狀態文字，方便後續確認沒有被外部替換。
    std::string read() const;
    // 驗證舊 state，建立獨特 .tmp，完整寫入、Flush，再替換正式 state。失敗清除本次暫存。
    void write(const std::string& text);
    // 安全開啟並取得檔案 stamp；不存在回傳 nullopt，其他異常回報錯誤。
    std::optional<FileStamp> inspect(const std::filesystem::path& relative) const;
    // 安全讀取受管理路徑的全部 bytes，供原稿／改寫比對等使用。
    std::string readFile(const std::filesystem::path& relative) const;
    // 開啟實際檔案、驗證身分與必要的內容，再透過 handle 刪除；未完成暫存可以只驗身分。
    void remove(const std::filesystem::path& relative, const FileStamp& expected, bool complete = true);
    // 回傳輸出根目錄。
    const std::filesystem::path& root() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// 完整接收後才發布正式檔；失敗或取消時由 destructor 刪除本次 .part。
class FileDownload {
public:
    // 設定檔案角色與安全保存路徑，保護父目錄；新下載建立獨占暫存，恢復模式沿用正式檔。
    FileDownload(const std::filesystem::path& outputDir, const Url& url,
                 const std::string& contentType = "", StoredFile role = StoredFile::Content);
    // 釋放實作物件，由其解構流程清理檔案 handle、未發布暫存及目錄 handles。
    ~FileDownload();
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    FileDownload(const FileDownload&) = delete;
    // 禁止複製此資源管理物件，避免重複持有並清理同一組資源。
    FileDownload& operator=(const FileDownload&) = delete;
    // 循環寫入指定長度的二進位資料至 .part，累計接收量與內容指紋，並檢查容量溢位。
    void write(const char* data, std::size_t size);
    // Flush、取得檔案身分、關閉 .part handle，再 rename 成正式檔；更新完成狀態。首次發布不允許覆寫。
    void commit();
    // 僅對已完成且持有的檔案改寫：驗證身分、建立新 .part、在關鍵點呼叫 checkpoint、寫入並 commit。
    void rewrite(const std::string& content,
                 const std::function<void(const FileStamp&, bool)>& checkpoint = {});
    // 把已完成檔移到新的深度根目錄；先驗證原檔、保護目的路徑，不重新從網路下載。
    void relocate(const std::filesystem::path& outputDir); // 最小深度降低時移動本次完成檔，不重抓。
    // 回傳正式檔路徑。
    const std::filesystem::path& path() const;
    // 完成後回傳正式檔容量；尚未完成則回傳目前暫存接收量。改寫中仍可保留舊正式檔容量的意義。
    std::uint64_t bytes() const;
    // 取得目前 .part 或正式檔的身分、長度與指紋，供 manifest 記錄。
    FileStamp stamp() const;
    // 開啟既有正式檔並完整驗證 stamp，建立可繼續參與離線改寫／搬移的 FileDownload 物件。
    static std::unique_ptr<FileDownload> restore(const std::filesystem::path& outputDir, const Url& url,
                                                const std::string& contentType, const FileStamp& expected,
                                                StoredFile role = StoredFile::Content);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    // 設定檔案角色與安全保存路徑，保護父目錄；新下載建立獨占暫存，恢復模式沿用正式檔。
    FileDownload(const std::filesystem::path& outputDir, const Url& url,
                  const std::string& contentType, StoredFile role, bool createNew);
};
