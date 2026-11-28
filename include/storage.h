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
bool sameFile(const FileStamp& a, const FileStamp& b, bool checkContent = true);
std::filesystem::path storedPath(const std::filesystem::path& directory, const Url& url,
                                 const std::string& contentType, StoredFile role = StoredFile::Content);

// 狀態檔與其他 task 產物共用安全路徑檢查；lock 避免兩個程序同時修改一個任務。
class StateFile {
public:
    explicit StateFile(const std::filesystem::path& outputDir);
    ~StateFile();
    bool exists() const;
    std::string read() const;
    void write(const std::string& text);
    std::optional<FileStamp> inspect(const std::filesystem::path& relative) const;
    std::string readFile(const std::filesystem::path& relative) const;
    void remove(const std::filesystem::path& relative, const FileStamp& expected, bool complete = true);
    const std::filesystem::path& root() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// 完整接收後才發布正式檔；失敗或取消時由 destructor 刪除本次 .part。
class FileDownload {
public:
    FileDownload(const std::filesystem::path& outputDir, const Url& url,
                 const std::string& contentType = "", StoredFile role = StoredFile::Content);
    ~FileDownload();
    FileDownload(const FileDownload&) = delete;
    FileDownload& operator=(const FileDownload&) = delete;
    void write(const char* data, std::size_t size);
    void commit();
    void rewrite(const std::string& content,
                 const std::function<void(const FileStamp&, bool)>& checkpoint = {});
    void relocate(const std::filesystem::path& outputDir); // 最小深度降低時移動本次完成檔，不重抓。
    const std::filesystem::path& path() const;
    std::uint64_t bytes() const;
    FileStamp stamp() const;
    static std::unique_ptr<FileDownload> restore(const std::filesystem::path& outputDir, const Url& url,
                                                const std::string& contentType, const FileStamp& expected,
                                                StoredFile role = StoredFile::Content);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    FileDownload(const std::filesystem::path& outputDir, const Url& url,
                  const std::string& contentType, StoredFile role, bool createNew);
};
