#include "filter.h"
#include <algorithm>
#include <cctype>
#include <limits>
#include <map>

namespace {
// 將類型與單位文字轉小寫。
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
}

// 移除開頭的點、轉小寫，將 jpeg→jpg、htm→html、all→空字串；檢查長度與字元。
std::string normalizeFileType(std::string type) {
    type = lower(type);
    if (!type.empty() && type[0] == '.') type.erase(0, 1);
    if (type == "all") return {};
    if (type == "jpeg") type = "jpg";
    if (type == "htm") type = "html";
    if (type.size() > 32) throw std::runtime_error("File type is too long.");
    for (unsigned char c : type) if (!std::isalnum(c)) throw std::runtime_error("File type must be a single extension, for example jpg.");
    return type;
}

// 解析整數與 B／KB／MB／GB 單位，KB=1024，檢查數值與乘法溢位，回傳 bytes。
std::uint64_t parseSize(const std::string& text) {
    std::uint64_t value = 0;
    std::size_t position = 0;
    while (position < text.size() && std::isdigit(static_cast<unsigned char>(text[position]))) {
        unsigned digit = text[position++] - '0';
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) throw std::runtime_error("Size overflows uint64.");
        value = value * 10 + digit;
    }
    if (!position) throw std::runtime_error("Size must be a non-negative integer with optional B/KB/MB/GB suffix.");
    auto unit = lower(text.substr(position));
    std::uint64_t factor;
    if (unit.empty() || unit == "b") factor = 1;
    else if (unit == "kb") factor = 1024;
    else if (unit == "mb") factor = 1024 * 1024;
    else if (unit == "gb") factor = 1024ULL * 1024 * 1024;
    else throw std::runtime_error("Size unit must be B, KB, MB or GB; KB is 1024 bytes.");
    if (value > std::numeric_limits<std::uint64_t>::max() / factor) throw std::runtime_error("Size overflows uint64.");
    return value * factor;
}

// 無類型條件就通過；先查 Content-Type 對照表，無對應時以 URL 副檔名輔助。
bool matchesType(const Config& config, const ResponseMeta& response, const Url& url) {
    if (config.fileType.empty()) return true;
    static const std::map<std::string, std::string> types = {
        {"image/jpeg", "jpg"}, {"image/pjpeg", "jpg"}, {"image/png", "png"}, {"image/gif", "gif"},
        {"image/webp", "webp"}, {"image/svg+xml", "svg"}, {"image/x-icon", "ico"}, {"image/vnd.microsoft.icon", "ico"},
        {"text/html", "html"}, {"application/xhtml+xml", "html"}, {"text/css", "css"}, {"text/plain", "txt"},
        {"text/javascript", "js"}, {"application/javascript", "js"}, {"application/pdf", "pdf"},
        {"application/zip", "zip"}, {"application/msword", "doc"}, {"application/vnd.ms-powerpoint", "ppt"},
        {"application/vnd.openxmlformats-officedocument.wordprocessingml.document", "docx"},
        {"application/vnd.openxmlformats-officedocument.presentationml.presentation", "pptx"},
        {"font/woff", "woff"}, {"font/woff2", "woff2"}, {"font/ttf", "ttf"}, {"audio/mpeg", "mp3"}, {"video/mp4", "mp4"}
    };
    auto mime = lower(response.contentType.substr(0, response.contentType.find(';')));
    auto first = mime.find_first_not_of(" \t"), last = mime.find_last_not_of(" \t");
    mime = first == std::string::npos ? "" : mime.substr(first, last - first + 1);
    auto found = types.find(mime);
    if (found != types.end()) return config.fileType == found->second;
    auto extension = std::filesystem::path(url.path).extension().string();
    try { return normalizeFileType(extension) == config.fileType; }
    catch (const std::runtime_error&) { return false; }
}

// 同時檢查 size > minSize 與 size <= maxSize，未設定的一邊不限制。
bool matchesSize(const Config& config, std::uint64_t size) {
    return (!config.minSize || size > *config.minSize) && (!config.maxSize || size <= *config.maxSize);
}
