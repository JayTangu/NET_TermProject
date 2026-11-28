#include "storage.h"
#include <winsock2.h>
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

namespace {
std::runtime_error fileError(const std::string& action) {
    return std::runtime_error(action + " (Windows error " + std::to_string(GetLastError()) + ").");
}

// ~ 為 escape 前綴；大寫也編碼，避免 Windows 大小寫不敏感的目錄碰撞。
std::string safeSegment(const std::string& input) {
    const char* hex = "0123456789ABCDEF";
    std::string result;
    for (std::size_t i = 0; i < input.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(input[i]);
        bool safe = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (c == '.' && i + 1 < input.size()) safe = true;
        if (safe) result += static_cast<char>(c);
        else { result += '~'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    if (result.empty()) result = "~00";
    // 超長路徑明確失敗；不能截斷檔名造成碰撞。
    if (result.size() > 160) throw std::runtime_error("URL path segment is too long for this Windows build.");
    return result;
}

std::string urlId(const Url& url) {
    // 固定 FNV-1a，避免 std::hash 的實作差異；既有檔案一律拒絕覆寫。
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : url.str()) { hash ^= c; hash *= 1099511628211ULL; }
    std::ostringstream output;
    output << std::hex << std::setw(16) << std::setfill('0') << hash;
    return output.str();
}

fs::path relativePath(const Url& url, const std::string& contentType) {
    fs::path result("h_" + safeSegment(url.host) + (url.port == 80 ? "" : "~p" + std::to_string(url.port)));
    std::size_t position = 1;
    while (true) {
        auto slash = url.path.find('/', position);
        if (slash == std::string::npos) break;
        result /= "d_" + safeSegment(url.path.substr(position, slash - position));
        position = slash + 1;
    }
    std::string leaf = url.path.substr(position);
    if (leaf.empty()) leaf = "index.html";
    auto kind = documentKind(contentType, url);
    auto currentExtension = fs::path(leaf).extension().string();
    std::transform(currentExtension.begin(), currentExtension.end(), currentExtension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (kind == DocumentKind::Html && currentExtension != ".html" && currentExtension != ".htm") leaf += ".html";
    if (kind == DocumentKind::Css && currentExtension != ".css") leaf += ".css";
    auto dot = leaf.rfind('.');
    std::string stem = leaf, extension;
    if (dot != std::string::npos && dot > 0 && leaf.size() - dot <= 12) {
        stem = leaf.substr(0, dot);
        extension = "." + safeSegment(leaf.substr(dot + 1));
    }
    // 前綴避免 CON、NUL、COM1 等保留名；~f 區別正式檔與目錄。
    result /= "f_" + safeSegment(stem) + "~f" + urlId(url) + extension;
    return result;
}
} // namespace

namespace {
void lockDirectory(std::vector<HANDLE>& directories, const fs::path& path, bool ancestorOnly = false) {
        DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) throw fileError("Cannot inspect output directory");
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("Output path contains a reparse point or a non-directory component.");
        HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            // 某些帳號 ACL/受限執行環境只允許 traverse 家目錄，不能開啟其 handle。
            // 僅對輸出範圍之外的祖先允許 attributes 檢查；輸出目錄本身必須鎖定。
            if (ancestorOnly && GetLastError() == ERROR_ACCESS_DENIED) return;
            throw fileError("Cannot protect output directory: " + path.u8string());
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info)) {
            auto error = fileError("Cannot inspect output directory");
            CloseHandle(handle);
            throw error;
        }
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            CloseHandle(handle);
            throw std::runtime_error("Output path contains a reparse point or a non-directory component.");
        }
        // 檢查實際解析後的位置，防止祖先路徑在 attributes 檢查後被替換成 junction。
        std::wstring resolved(32768, L'\0');
        DWORD count = GetFinalPathNameByHandleW(handle, resolved.data(), static_cast<DWORD>(resolved.size()), FILE_NAME_NORMALIZED);
        if (count == 0 || count >= resolved.size()) {
            auto error = fileError("Cannot verify resolved output directory");
            CloseHandle(handle);
            throw error;
        }
        resolved.resize(count);
        if (resolved.rfind(L"\\\\?\\", 0) == 0) resolved.erase(0, 4);
        auto expected = path.lexically_normal().wstring();
        while (resolved.size() > 3 && resolved.back() == L'\\') resolved.pop_back();
        while (expected.size() > 3 && expected.back() == L'\\') expected.pop_back();
        if (CompareStringOrdinal(resolved.c_str(), -1, expected.c_str(), -1, TRUE) != CSTR_EQUAL) {
            CloseHandle(handle);
            throw std::runtime_error("Resolved output directory differs from the requested path.");
        }
        try { directories.push_back(handle); }
        catch (...) { CloseHandle(handle); throw; }
    }

void closeDirectories(std::vector<HANDLE>& handles) {
    for (auto it = handles.rbegin(); it != handles.rend(); ++it) CloseHandle(*it);
}
void protectDirectories(std::vector<HANDLE>& handles, const fs::path& root, const fs::path& parent, bool create) {
    auto drive = root.root_name().wstring();
    if (drive.size() != 2 || drive[1] != L':') throw std::runtime_error("Output directory must be on a local Windows drive.");
    fs::path directory = root.root_path();
    lockDirectory(handles, directory, directory != root);
    bool inOutput = directory == root;
    for (const auto& component : parent.relative_path()) {
        directory /= component;
        if (create) {
            std::error_code error;
            fs::create_directory(directory, error);
            if (error) throw std::runtime_error("Cannot create output directory (" + error.message() + ").");
        }
        if (directory == root) inOutput = true;
        lockDirectory(handles, directory, !inOutput);
    }
}
} // namespace

struct FileDownload::Impl {
    Url url;
    std::string contentType;
    StoredFile role = StoredFile::Content;
    fs::path finalPath, partPath;
    HANDLE file = INVALID_HANDLE_VALUE;
    std::vector<HANDLE> directories;
    std::uint64_t received = 0;
    std::uint64_t publishedBytes = 0;
    std::uint64_t hash = 14695981039346656037ULL, publishedHash = 14695981039346656037ULL;
    bool ownsPart = false;
    bool completed = false;
    bool replacing = false;
    BY_HANDLE_FILE_INFORMATION identity{};

    ~Impl() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (ownsPart) DeleteFileW(partPath.c_str());
        closeDirectories(directories);
    }

    void openPart() {
        file = CreateFileW(partPath.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) throw fileError("Cannot create new .part file");
        ownsPart = true;
        received = 0;
        hash = 14695981039346656037ULL;
    }

    void checkOwnedFile() {
        HANDLE handle = CreateFileW(finalPath.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) throw fileError("Cannot verify owned download");
        BY_HANDLE_FILE_INFORMATION actual{};
        bool ok = GetFileInformationByHandle(handle, &actual) &&
                  !(actual.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                  actual.dwVolumeSerialNumber == identity.dwVolumeSerialNumber &&
                  actual.nFileIndexHigh == identity.nFileIndexHigh && actual.nFileIndexLow == identity.nFileIndexLow;
        CloseHandle(handle);
        if (!ok) throw std::runtime_error("Downloaded file was replaced; refusing to overwrite it.");
    }


};

FileDownload::FileDownload(const fs::path& outputDir, const Url& url, const std::string& contentType, StoredFile role)
    : FileDownload(outputDir, url, contentType, role, true) {}

FileDownload::FileDownload(const fs::path& outputDir, const Url& url, const std::string& contentType, StoredFile role, bool createNew)
    : impl(std::make_unique<Impl>()) {
    impl->url = url;
    impl->contentType = contentType;
    impl->role = role;
    fs::path root = fs::absolute(outputDir).lexically_normal();
    while (root.has_relative_path() && root.filename().empty()) root = root.parent_path();
    // 僅允許一般本機磁碟路徑，避免 Win32 device namespace 與網路 reparse 行為。
    auto rootName = root.root_name().wstring();
    if (rootName.size() != 2 || rootName[1] != L':')
        throw std::runtime_error("Output directory must be on a local Windows drive.");
    auto relative = relativePath(url, contentType);
    if (role == StoredFile::Original) {
        relative = fs::path(".download_sources") / relative;
        relative += L".original";
    }
    impl->finalPath = root / relative;
    impl->partPath = impl->finalPath;
    impl->partPath += L".part";
    if (impl->partPath.native().size() >= MAX_PATH)
        throw std::runtime_error("Output path exceeds the supported Windows MAX_PATH; choose a shorter output directory.");

    // 鎖住整條父目錄鏈，拒絕 junction/symlink，且不允許下載期間被 rename/delete。
    protectDirectories(impl->directories, root, impl->finalPath.parent_path(), true);
    DWORD existing = GetFileAttributesW(impl->finalPath.c_str());
    if (createNew && existing != INVALID_FILE_ATTRIBUTES)
        throw std::runtime_error("Destination already exists. Use a new output directory or resume/restart its saved task.");
    if (createNew) impl->openPart();
}

FileDownload::~FileDownload() = default;

void FileDownload::write(const char* data, std::size_t size) {
    if (impl->received > std::numeric_limits<std::uint64_t>::max() - size)
        throw std::runtime_error("Downloaded byte count overflow.");
    while (size > 0) {
        DWORD written = 0;
        DWORD count = static_cast<DWORD>(std::min<std::size_t>(size, 1024 * 1024));
        if (!WriteFile(impl->file, data, count, &written, nullptr)) throw fileError("Write failed");
        if (written == 0) throw std::runtime_error("File write made no progress.");
        for (DWORD i = 0; i < written; ++i) { impl->hash ^= static_cast<unsigned char>(data[i]); impl->hash *= 1099511628211ULL; }
        data += written;
        size -= written;
        impl->received += written;
    }
}

void FileDownload::commit() {
    if (!FlushFileBuffers(impl->file)) throw fileError("Cannot flush downloaded file");
    BY_HANDLE_FILE_INFORMATION nextIdentity{};
    if (!GetFileInformationByHandle(impl->file, &nextIdentity)) throw fileError("Cannot identify downloaded file");
    HANDLE handle = impl->file;
    impl->file = INVALID_HANDLE_VALUE;
    if (!CloseHandle(handle)) throw fileError("Cannot close downloaded file");
    // 首次發布不得覆寫；改寫僅允許替換本次建立、且 identity 仍相同的目的檔。
    if (impl->replacing) impl->checkOwnedFile();
    DWORD flags = MOVEFILE_WRITE_THROUGH | (impl->replacing ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(impl->partPath.c_str(), impl->finalPath.c_str(), flags))
        throw fileError("Cannot publish completed download");
    impl->ownsPart = false;
    impl->completed = true;
    impl->replacing = false;
    impl->identity = nextIdentity;
    impl->publishedBytes = impl->received;
    impl->publishedHash = impl->hash;
}

void FileDownload::rewrite(const std::string& content, const std::function<void(const FileStamp&, bool)>& checkpoint) {
    if (!impl->completed || impl->ownsPart) throw std::runtime_error("Only a completed owned file can be rewritten.");
    impl->checkOwnedFile();
    impl->replacing = true;
    impl->openPart();
    if (checkpoint) checkpoint(stamp(), false);
    write(content.data(), content.size());
    if (checkpoint) checkpoint(stamp(), true);
    commit();
}

void FileDownload::relocate(const fs::path& outputDir) {
    if (!impl->completed || impl->ownsPart) throw std::runtime_error("Only a completed owned file can be relocated.");
    impl->checkOwnedFile();
    // 沿用相同的安全路徑檢查與父目錄鎖；目的檔與 .part 均不得已存在。
    FileDownload destination(outputDir, impl->url, impl->contentType, impl->role);
    HANDLE handle = destination.impl->file;
    destination.impl->file = INVALID_HANDLE_VALUE;
    if (!CloseHandle(handle)) throw fileError("Cannot close relocation placeholder");
    if (!DeleteFileW(destination.impl->partPath.c_str())) throw fileError("Cannot remove relocation placeholder");
    destination.impl->ownsPart = false;
    impl->checkOwnedFile();
    if (!MoveFileExW(impl->finalPath.c_str(), destination.impl->finalPath.c_str(), MOVEFILE_WRITE_THROUGH))
        throw fileError("Cannot relocate completed download");
    destination.impl->received = impl->received;
    destination.impl->publishedBytes = impl->publishedBytes;
    destination.impl->hash = impl->hash;
    destination.impl->publishedHash = impl->publishedHash;
    destination.impl->identity = impl->identity;
    destination.impl->completed = true;
    impl.swap(destination.impl);
}

const fs::path& FileDownload::path() const { return impl->finalPath; }
std::uint64_t FileDownload::bytes() const { return impl->completed ? impl->publishedBytes : impl->received; }

bool sameFile(const FileStamp& a, const FileStamp& b, bool checkContent) {
    return a.volume == b.volume && a.indexHigh == b.indexHigh && a.indexLow == b.indexLow &&
           (!checkContent || (a.size == b.size && a.hash == b.hash));
}

fs::path storedPath(const fs::path& directory, const Url& url, const std::string& contentType, StoredFile role) {
    auto relative = relativePath(url, contentType);
    if (role == StoredFile::Original) { relative = fs::path(".download_sources") / relative; relative += L".original"; }
    return fs::absolute(directory).lexically_normal() / relative;
}

namespace {
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
struct DirectoryGuard {
    std::vector<HANDLE> handles;
    ~DirectoryGuard() { closeDirectories(handles); }
};

FileStamp handleStamp(HANDLE handle, bool hashContent) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) throw fileError("Cannot inspect managed file");
    if (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
        throw std::runtime_error("Managed file is a reparse point or directory.");
    FileStamp result;
    result.volume = info.dwVolumeSerialNumber;
    result.indexHigh = info.nFileIndexHigh; result.indexLow = info.nFileIndexLow;
    result.size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    if (hashContent) {
        LARGE_INTEGER zero{};
        if (!SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN)) throw fileError("Cannot seek managed file");
        char data[65536]; DWORD count = 0;
        do {
            if (!ReadFile(handle, data, sizeof(data), &count, nullptr)) throw fileError("Cannot read managed file");
            for (DWORD i = 0; i < count; ++i) { result.hash ^= static_cast<unsigned char>(data[i]); result.hash *= 1099511628211ULL; }
        } while (count);
    }
    return result;
}

fs::path checkedPath(const fs::path& root, const fs::path& relative) {
    if (relative.empty() || relative.has_root_path()) throw std::runtime_error("Invalid managed relative path.");
    for (const auto& part : relative) {
        auto name = part.wstring();
        if (name.empty() || name == L"." || name == L".." || name.back() == L'.' || name.back() == L' ' ||
            name.find_first_of(L":*?\"<>|") != std::wstring::npos)
            throw std::runtime_error("Unsafe managed relative path.");
    }
    return root / relative;
}

bool missing(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
    throw fileError("Cannot inspect managed path");
}

bool parentsExist(const fs::path& root, const fs::path& parent) {
    fs::path current = root;
    auto relative = parent.lexically_relative(root);
    if (relative == L".") return true;
    for (const auto& component : relative) {
        current /= component;
        if (missing(current)) return false;
        DWORD attributes = GetFileAttributesW(current.c_str());
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
            throw std::runtime_error("Managed path contains a reparse point or non-directory component.");
    }
    return true;
}
} // namespace

FileStamp FileDownload::stamp() const {
    auto result = impl->ownsPart ? handleStamp(impl->file, false) : FileStamp{};
    if (!impl->ownsPart) {
        result.volume = impl->identity.dwVolumeSerialNumber;
        result.indexHigh = impl->identity.nFileIndexHigh;
        result.indexLow = impl->identity.nFileIndexLow;
    }
    result.size = bytes();
    result.hash = impl->ownsPart ? impl->hash : impl->publishedHash;
    // 改寫中的 received/hash 屬於新 .part，bytes() 則仍代表上一份正式檔案。
    if (impl->ownsPart) result.size = impl->received;
    return result;
}

std::unique_ptr<FileDownload> FileDownload::restore(const fs::path& outputDir, const Url& url,
        const std::string& contentType, const FileStamp& expected, StoredFile role) {
    auto file = std::unique_ptr<FileDownload>(new FileDownload(outputDir, url, contentType, role, false));
    Handle handle;
    handle.value = CreateFileW(file->impl->finalPath.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle.value == INVALID_HANDLE_VALUE) throw fileError("Cannot restore downloaded file");
    if (!sameFile(handleStamp(handle.value, true), expected))
        throw std::runtime_error("Saved file changed; refusing to overwrite it.");
    if (!GetFileInformationByHandle(handle.value, &file->impl->identity)) throw fileError("Cannot identify restored file");
    file->impl->completed = true;
    file->impl->received = file->impl->publishedBytes = expected.size;
    file->impl->hash = file->impl->publishedHash = expected.hash;
    return file;
}

struct StateFile::Impl {
    fs::path root;
    DirectoryGuard directories;
    Handle lock;
    mutable std::optional<FileStamp> stateStamp;
    unsigned counter = 0;
};

StateFile::StateFile(const fs::path& outputDir) : impl(std::make_unique<Impl>()) {
    impl->root = fs::absolute(outputDir).lexically_normal();
    while (impl->root.has_relative_path() && impl->root.filename().empty()) impl->root = impl->root.parent_path();
    protectDirectories(impl->directories.handles, impl->root, impl->root, true);
    auto lock = impl->root / L".download_lock";
    impl->lock.value = CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (impl->lock.value == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Cannot lock this output directory; another task or an existing .download_lock prevents use.");
}
StateFile::~StateFile() = default;
const fs::path& StateFile::root() const { return impl->root; }
bool StateFile::exists() const { return !missing(impl->root / L".download_state.txt"); }

std::optional<FileStamp> StateFile::inspect(const fs::path& relative) const {
    auto path = checkedPath(impl->root, relative);
    if (!parentsExist(impl->root, path.parent_path())) return std::nullopt;
    if (missing(path)) return std::nullopt;
    DirectoryGuard parents;
    protectDirectories(parents.handles, impl->root, path.parent_path(), false);
    Handle handle;
    handle.value = CreateFileW(path.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle.value == INVALID_HANDLE_VALUE) throw fileError("Cannot inspect saved file");
    return handleStamp(handle.value, true);
}

std::string StateFile::readFile(const fs::path& relative) const {
    auto path = checkedPath(impl->root, relative);
    DirectoryGuard parents;
    protectDirectories(parents.handles, impl->root, path.parent_path(), false);
    Handle handle;
    handle.value = CreateFileW(path.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle.value == INVALID_HANDLE_VALUE) throw fileError("Cannot read saved file");
    handleStamp(handle.value, false);
    std::string text;
    char buffer[65536]; DWORD count;
    do {
        if (!ReadFile(handle.value, buffer, sizeof(buffer), &count, nullptr)) throw fileError("Cannot read saved bytes");
        text.append(buffer, count);
    } while (count);
    return text;
}
std::string StateFile::read() const {
    impl->stateStamp = inspect(L".download_state.txt");
    return readFile(L".download_state.txt");
}

void StateFile::write(const std::string& text) {
    auto old = inspect(L".download_state.txt");
    if (old.has_value() != impl->stateStamp.has_value() || (old && !sameFile(*old, *impl->stateStamp)))
        throw std::runtime_error("State file changed outside this task; refusing replacement.");
    fs::path temporary = impl->root / (".download_state." + std::to_string(GetCurrentProcessId()) +
                                       "-" + std::to_string(++impl->counter) + ".tmp");
    Handle handle;
    handle.value = CreateFileW(temporary.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle.value == INVALID_HANDLE_VALUE) throw fileError("Cannot create state temporary file");
    try {
        std::size_t offset = 0;
        while (offset < text.size()) {
            DWORD written = 0;
            DWORD count = static_cast<DWORD>(std::min<std::size_t>(65536, text.size() - offset));
            if (!WriteFile(handle.value, text.data() + offset, count, &written, nullptr) || written == 0)
                throw fileError("Cannot write state file");
            offset += written;
        }
        if (!FlushFileBuffers(handle.value)) throw fileError("Cannot flush state file");
        FileStamp next = handleStamp(handle.value, false);
        next.hash = 14695981039346656037ULL;
        for (unsigned char c : text) { next.hash ^= c; next.hash *= 1099511628211ULL; }
        CloseHandle(handle.value); handle.value = INVALID_HANDLE_VALUE;
        DWORD flags = MOVEFILE_WRITE_THROUGH | (old ? MOVEFILE_REPLACE_EXISTING : 0);
        if (!MoveFileExW(temporary.c_str(), (impl->root / L".download_state.txt").c_str(), flags))
            throw fileError("Cannot atomically replace state file");
        impl->stateStamp = next;
    } catch (...) {
        if (handle.value != INVALID_HANDLE_VALUE) { CloseHandle(handle.value); handle.value = INVALID_HANDLE_VALUE; }
        DeleteFileW(temporary.c_str());
        throw;
    }
}

void StateFile::remove(const fs::path& relative, const FileStamp& expected, bool complete) {
    auto path = checkedPath(impl->root, relative);
    if (!parentsExist(impl->root, path.parent_path())) return;
    if (missing(path)) return;
    DirectoryGuard parents;
    protectDirectories(parents.handles, impl->root, path.parent_path(), false);
    Handle handle;
    handle.value = CreateFileW(path.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES | DELETE, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle.value == INVALID_HANDLE_VALUE) throw fileError("Cannot open owned file for cleanup");
    if (!sameFile(handleStamp(handle.value, complete), expected, complete))
        throw std::runtime_error("Managed file changed; refusing to delete it: " + relative.u8string());
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (!SetFileInformationByHandle(handle.value, FileDispositionInfo, &disposition, sizeof(disposition)))
        throw fileError("Cannot delete owned file");
}
