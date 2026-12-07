#include "cli.h"
#include "parser.h"
#include "filter.h"
#include <winsock2.h>
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <iostream>
#include <limits>
#include <set>

namespace {
// 讀一行輸入。真正 console 用 UTF-16 ReadConsoleW；pipe／測試輸入用 UTF-8 getline，再轉為寬字串。去掉行尾 CR/LF。
std::wstring readLine() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(input, &mode)) {
        // 真正的 Windows console 以 UTF-16 讀取，保留中文輸出目錄。
        std::wstring value;
        while (true) {
            wchar_t buffer[1024];
            DWORD count = 0;
            if (!ReadConsoleW(input, buffer, 1024, &count, nullptr) || count == 0)
                throw std::runtime_error("Cannot read console input.");
            value.append(buffer, count);
            auto newline = value.find(L'\n');
            if (newline != std::wstring::npos) {
                value.resize(newline);
                if (!value.empty() && value.back() == L'\r') value.pop_back();
                return value;
            }
        }
    }
    // pipe / 自動化測試採 UTF-8，與命令列的 Unicode argv 同樣可表達中文。
    std::string value;
    if (!std::getline(std::cin, value)) throw std::runtime_error("Missing input line.");
    if (!value.empty() && value.back() == '\r') value.pop_back();
    if (value.empty()) return {};
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                   static_cast<int>(value.size()), nullptr, 0);
    if (count == 0) throw std::runtime_error("Redirected input must be UTF-8.");
    std::wstring result(count, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), count);
    return result;
}

// 將 Windows 寬字串轉成程式使用的 UTF-8 字串。
std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                    static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (count == 0) throw std::runtime_error("Invalid Unicode input.");
    std::string result(count, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), count, nullptr, nullptr);
    return result;
}

// 逐字解析非負整數，檢查 int 溢位。同時供深度與 worker 數字解析使用；worker 是否大於 0 由外層再檢查。
int parseDepth(const std::string& text) {
    int depth = 0;
    if (text.empty()) throw std::runtime_error("Depth must be a non-negative integer.");
    for (unsigned char c : text) {
        if (c < '0' || c > '9' || depth > (std::numeric_limits<int>::max() - (c - '0')) / 10)
            throw std::runtime_error("Depth must be a non-negative integer within the int range.");
        depth = depth * 10 + c - '0';
    }
    return depth;
}

// 不分大小寫解析 yes／no，其餘輸入報錯。
bool parseExternal(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (text == "yes") return true;
    if (text == "no") return false;
    throw std::runtime_error("--external must be yes or no.");
}
} // namespace

// 顯示支援選項、預設值、深度與篩選規則。
void showUsage() {
    std::cout << "Website Downloader - stage 6\n"
              << "Usage: downloader.exe <http://URL> <output-directory> [--depth N] [--external yes|no]\n"
              << "       [--threads N] [--type EXT|all] [--min-size SIZE] [--max-size SIZE] [--resume|--restart]\n"
              << "       downloader.exe     (interactive input)\n"
              << "Defaults: depth 0, external no. Page resources keep the same depth; a/area links add 1.\n"
              << "Depth 0 files use <output-directory>; actual depth N files use its depth_N subdirectory.\n"
              << "Resume/restart load saved options when omitted; explicit options must match the saved task.\n"
              << "Defaults: threads 1, all types, no size limit. Types use MIME then extension; jpg/jpeg are equivalent.\n"
              << "Sizes: integer B/KB/MB/GB (KB=1024 bytes); size > minimum and size <= maximum. Filters combine with AND.\n"
              << "HTML/CSS are still read to discover resources when excluded from saved files.\n";
}

// 詢問 resume 或 restart；無效回答不會自動選擇刪除。
RunMode askSavedTaskAction() {
    std::cout << "Saved task found. Enter resume or restart: " << std::flush;
    auto answer = utf8(readLine());
    if (answer == "resume") return RunMode::Resume;
    if (answer == "restart") return RunMode::Restart;
    throw std::runtime_error("Choose resume or restart explicitly; no files were deleted.");
}

// 無參數進互動模式，否則讀命令列；檢查未知、重複、缺少值、互斥模式與大小範圍，正規化 URL，回傳 Config。
Config parseArguments(int argc, wchar_t* argv[]) {
    Config config;
    if (argc == 1) {
        std::cout << "HTTP URL: " << std::flush;
        std::wstring url = readLine();
        std::cout << "Output directory: " << std::flush;
        std::wstring output = readLine();
        config.url = utf8(url);
        config.outputDir = output;
        std::cout << "Recursion depth [0]: " << std::flush;
        auto depth = utf8(readLine());
        if (!depth.empty()) { config.maxDepth = parseDepth(depth); config.depthProvided = true; }
        std::cout << "Download external hosts? [no] (yes/no): " << std::flush;
        auto external = utf8(readLine());
        if (!external.empty()) { config.allowExternal = parseExternal(external); config.externalProvided = true; }
        std::cout << "Maximum simultaneous downloads [1]: " << std::flush;
        auto threads = utf8(readLine());
        if (!threads.empty()) { config.maxThreads = parseDepth(threads); config.threadsProvided = true; }
        std::cout << "File type [all] (example jpg): " << std::flush;
        auto type = utf8(readLine());
        if (!type.empty()) { config.fileType = normalizeFileType(type); config.typeProvided = true; }
        std::cout << "Minimum size, exclusive [none] (example 100KB): " << std::flush;
        auto minimum = utf8(readLine());
        if (!minimum.empty()) { config.minSize = parseSize(minimum); config.minProvided = true; }
        std::cout << "Maximum size, inclusive [none]: " << std::flush;
        auto maximum = utf8(readLine());
        if (!maximum.empty()) { config.maxSize = parseSize(maximum); config.maxProvided = true; }
    } else {
        if (argc < 3) throw std::runtime_error("URL and output directory are required. See --help.");
        config.url = utf8(argv[1]);
        config.outputDir = argv[2];
        std::set<std::string> seen;
        for (int i = 3; i < argc; ++i) {
            auto option = utf8(argv[i]);
            if (option == "--resume" || option == "--restart") {
                if (config.mode != RunMode::Ask) throw std::runtime_error("--resume and --restart are mutually exclusive and cannot repeat.");
                config.mode = option == "--resume" ? RunMode::Resume : RunMode::Restart;
                continue;
            }
            if (option != "--depth" && option != "--external" && option != "--threads" &&
                option != "--type" && option != "--min-size" && option != "--max-size")
                throw std::runtime_error("Unknown option: " + option);
            if (!seen.insert(option).second) throw std::runtime_error("Duplicate option: " + option);
            if (++i == argc) throw std::runtime_error("Missing value for " + option);
            auto value = utf8(argv[i]);
            if (option == "--depth") { config.maxDepth = parseDepth(value); config.depthProvided = true; }
            else if (option == "--external") { config.allowExternal = parseExternal(value); config.externalProvided = true; }
            else if (option == "--threads") { config.maxThreads = parseDepth(value); config.threadsProvided = true; }
            else if (option == "--type") { config.fileType = normalizeFileType(value); config.typeProvided = true; }
            else if (option == "--min-size") { config.minSize = parseSize(value); config.minProvided = true; }
            else { config.maxSize = parseSize(value); config.maxProvided = true; }
        }
    }
    config.url = parseURL(config.url).str();
    if (config.outputDir.empty()) throw std::runtime_error("Output directory cannot be empty.");
    if (config.maxThreads < 1) throw std::runtime_error("--threads must be a positive integer.");
    if (config.minSize && config.maxSize && *config.minSize >= *config.maxSize)
        throw std::runtime_error("Minimum size must be smaller than maximum size.");
    return config;
}
