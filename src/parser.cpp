#include "parser.h"
#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <stdexcept>
#include <vector>

namespace {
// 轉小寫，供 scheme、host、tag 等比對。
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// 檢查 URL 為允許的 ASCII 字元、拒絕空白／反斜線／控制字元，並驗證 %HH。
void validateCharacters(const std::string& value) {
    for (std::size_t i = 0; i < value.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(value[i]);
        if (c <= 32 || c >= 127 || c == '\\')
            throw std::runtime_error("URL must use ASCII, without spaces, control characters or backslashes; percent-encode other characters.");
        if (c == '%') {
            if (i + 2 >= value.size() || !std::isxdigit(static_cast<unsigned char>(value[i+1])) ||
                !std::isxdigit(static_cast<unsigned char>(value[i+2])))
                throw std::runtime_error("Invalid percent escape in URL.");
            i += 2;
        }
    }
}

// RFC dot-segment 移除保留空 segment，不能把 /a//b 與 /a/b 合併。
std::string normalizePath(std::string input) {
    std::string output;
    while (!input.empty()) {
        if (input.rfind("../", 0) == 0) input.erase(0, 3);
        else if (input.rfind("./", 0) == 0) input.erase(0, 2);
        else if (input.rfind("/./", 0) == 0) input.erase(0, 2);
        else if (input == "/.") input = "/";
        else if (input.rfind("/../", 0) == 0 || input == "/..") {
            input = input == "/.." ? "/" : input.substr(3);
            auto slash = output.rfind('/');
            output.erase(slash == std::string::npos ? 0 : slash);
        } else if (input == "." || input == "..") input.clear();
        else {
            auto end = input.find('/', input.front() == '/' ? 1 : 0);
            if (end == std::string::npos) end = input.size();
            output += input.substr(0, end);
            input.erase(0, end);
        }
    }
    return output.empty() ? "/" : output;
}
} // namespace

// 回傳 host 與必要的 port；IPv6 host 加回方括號。
std::string Url::authority() const {
    std::string result = ipv6 ? "[" + host + "]" : host;
    if (port != (scheme == "https" ? 443 : 80)) result += ":" + std::to_string(port);
    return result;
}
// 回傳 path + query，供 GET request target 使用。
std::string Url::target() const { return path + query; }
// 將欄位組成正規化完整 URL，供 map／去重使用。
std::string Url::str() const { return scheme + "://" + authority() + target(); }

namespace {
// 拆解 scheme、host、port、path 與 query，驗證格式、正規化路徑並移除 fragment。
// HTTPS 僅供離線文件的未下載連結解析，HTTP client 入口仍拒絕 HTTPS。
Url parseNetworkURL(const std::string& input, bool allowHttps) {
    validateCharacters(input);
    auto schemeEnd = input.find("://");
    auto scheme = lower(input.substr(0, schemeEnd));
    if (schemeEnd == std::string::npos || (scheme != "http" && !(allowHttps && scheme == "https")))
        throw std::runtime_error("Only http:// URLs are supported; HTTPS/TLS is not implemented.");
    auto start = schemeEnd + 3;
    auto end = input.find_first_of("/?#", start);
    if (end == std::string::npos) end = input.size();
    std::string authority = input.substr(start, end - start);
    if (authority.empty() || authority.find('@') != std::string::npos)
        throw std::runtime_error("URL needs a host; user information is not supported.");
    Url url;
    url.scheme = scheme;
    url.port = scheme == "https" ? 443 : 80;
    std::string port;
    if (authority.front() == '[') {
        auto close = authority.find(']');
        if (close == std::string::npos) throw std::runtime_error("Invalid IPv6 host.");
        url.ipv6 = true;
        url.host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close+1] != ':') throw std::runtime_error("Invalid URL port.");
            port = authority.substr(close + 2);
            if (port.empty()) throw std::runtime_error("Empty URL port.");
        }
        if (url.host.find(':') == std::string::npos) throw std::runtime_error("Invalid IPv6 host.");
        for (unsigned char c : url.host)
            if (!std::isxdigit(c) && c != ':' && c != '.') throw std::runtime_error("Invalid IPv6 host.");
    } else {
        auto colon = authority.find(':');
        url.host = authority.substr(0, colon);
        if (colon != std::string::npos) {
            port = authority.substr(colon + 1);
            if (port.empty()) throw std::runtime_error("Empty URL port.");
        }
        for (unsigned char c : url.host)
            if (!std::isalnum(c) && c != '-' && c != '.') throw std::runtime_error("Invalid host.");
    }
    if (url.host.empty()) throw std::runtime_error("Empty host.");
    url.host = lower(url.host);
    if (!port.empty()) {
        unsigned value = 0;
        for (unsigned char c : port) {
            if (!std::isdigit(c) || value > 6553) throw std::runtime_error("Port must be 1..65535.");
            value = value * 10 + (c - '0');
            if (value > 65535) throw std::runtime_error("Port must be 1..65535.");
        }
        if (value == 0) throw std::runtime_error("Port must be 1..65535.");
        url.port = static_cast<unsigned short>(value);
    }
    std::string rest = input.substr(end);
    rest = rest.substr(0, rest.find('#'));
    auto question = rest.find('?');
    url.path = normalizePath(rest.substr(0, question));
    if (question != std::string::npos) url.query = rest.substr(question);
    return url;
}
} // namespace

// 對下載入口使用的 HTTP URL parser；不容許 HTTPS 下載。
Url parseURL(const std::string& input) { return parseNetworkURL(input, false); }

// 解析 HTTP redirect 等相對 URL，處理 /、../、query、//host 等情況。
Url resolveURL(const Url& base, const std::string& reference) {
    validateCharacters(reference);
    auto ref = reference.substr(0, reference.find('#'));
    // 冒號若在第一個 segment 中，代表 scheme，不可當作相對路徑。
    auto colon = ref.find(':');
    auto delim = ref.find_first_of("/?");
    if (colon != std::string::npos && (delim == std::string::npos || colon < delim))
        return parseURL(ref);
    if (ref.rfind("//", 0) == 0) return parseURL("http:" + ref);
    if (ref.empty()) return base;
    if (ref.front() == '?') return parseURL("http://" + base.authority() + base.path + ref);
    if (ref.front() == '/') return parseURL("http://" + base.authority() + ref);
    return parseURL("http://" + base.authority() +
                    base.path.substr(0, base.path.rfind('/') + 1) + ref);
}

namespace {
// 判斷 HTML／CSS 使用的空白字元。
bool space(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// 移除前後空白。
std::string trimSpace(const std::string& text) {
    std::size_t first = 0, end = text.size();
    while (first < end && space(static_cast<unsigned char>(text[first]))) ++first;
    while (end > first && space(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(first, end - first);
}

// 將 Unicode code point 編成 UTF-8；非法值轉為替代字元。
void appendUtf8(std::string& output, unsigned code) {
    if (code == 0 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) code = 0xfffd;
    if (code < 0x80) output += static_cast<char>(code);
    else if (code < 0x800) {
        output += static_cast<char>(0xc0 | (code >> 6));
        output += static_cast<char>(0x80 | (code & 63));
    } else if (code < 0x10000) {
        output += static_cast<char>(0xe0 | (code >> 12));
        output += static_cast<char>(0x80 | ((code >> 6) & 63));
        output += static_cast<char>(0x80 | (code & 63));
    } else {
        output += static_cast<char>(0xf0 | (code >> 18));
        output += static_cast<char>(0x80 | ((code >> 12) & 63));
        output += static_cast<char>(0x80 | ((code >> 6) & 63));
        output += static_cast<char>(0x80 | (code & 63));
    }
}

// 解碼常見 HTML named entity 與十進位／十六進位 numeric entity，例如 &amp;、&#65;。
std::string decodeEntities(const std::string& text) {
    static const std::map<std::string, std::string> named = {
        {"amp", "&"}, {"quot", "\""}, {"apos", "'"}, {"lt", "<"}, {"gt", ">"}, {"nbsp", "\xc2\xa0"}
    };
    std::string output;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '&') {
            auto end = text.find(';', i + 1);
            if (end != std::string::npos && end - i <= 16) {
                auto entity = text.substr(i + 1, end - i - 1);
                auto found = named.find(entity);
                if (found != named.end()) { output += found->second; i = end; continue; }
                if (!entity.empty() && entity[0] == '#') {
                    unsigned code = 0;
                    std::size_t position = 1;
                    unsigned radix = 10;
                    if (position < entity.size() && (entity[position] == 'x' || entity[position] == 'X')) {
                        radix = 16; ++position;
                    }
                    bool valid = position < entity.size();
                    for (; position < entity.size() && valid; ++position) {
                        auto digit = std::string("0123456789abcdef").find(static_cast<char>(std::tolower(static_cast<unsigned char>(entity[position]))));
                        if (digit >= radix || code > 0x10ffff / radix) valid = false;
                        else code = code * radix + static_cast<unsigned>(digit);
                    }
                    if (valid) { appendUtf8(output, code); i = end; continue; }
                }
            }
        }
        output += text[i];
    }
    return output;
}

// 僅產生 HTTP/HTTPS 的 absolute reference；其他 scheme 不排程、也不改寫。
std::string absoluteReference(const std::string& base, const std::string& value) {
    const char* hex = "0123456789ABCDEF";
    std::string ref;
    for (unsigned char c : trimSpace(value)) {
        if (c == '\r' || c == '\n' || c == '\t') continue;
        if (c == ' ' || c >= 127 || c == '"' || c == '<' || c == '>') {
            ref += '%'; ref += hex[c >> 4]; ref += hex[c & 15];
        } else ref += static_cast<char>(c);
    }
    auto hash = ref.find('#');
    std::string fragment = hash == std::string::npos ? "" : ref.substr(hash);
    ref = ref.substr(0, hash);
    try {
        auto colon = ref.find(':');
        auto delimiter = ref.find_first_of("/?");
        if (colon != std::string::npos && (delimiter == std::string::npos || colon < delimiter))
            return parseNetworkURL(ref, true).str() + fragment;
        Url url = parseNetworkURL(base, true);
        std::string prefix = url.scheme + "://" + url.authority();
        if (ref.rfind("//", 0) == 0) return parseNetworkURL(url.scheme + ":" + ref, true).str() + fragment;
        if (ref.empty()) return url.str() + fragment;
        if (ref[0] == '?') return parseNetworkURL(prefix + url.path + ref, true).str() + fragment;
        if (ref[0] == '/') return parseNetworkURL(prefix + ref, true).str() + fragment;
        return parseNetworkURL(prefix + url.path.substr(0, url.path.rfind('/') + 1) + ref, true).str() + fragment;
    } catch (const std::runtime_error&) { return {}; }
}

// 跳過 CSS 空白與 /* ... */ 註解。
void cssWhitespace(const std::string& text, std::size_t& position) {
    while (position < text.size()) {
        if (space(static_cast<unsigned char>(text[position]))) ++position;
        else if (text.compare(position, 2, "/*") == 0) {
            auto end = text.find("*/", position + 2);
            position = end == std::string::npos ? text.size() : end + 2;
        } else break;
    }
}

// 消耗一個 CSS escape（含最多六個 hex 字元與可選空白）。
void cssEscape(const std::string& text, std::size_t& position, std::string& output) {
    ++position; // backslash
    if (position == text.size()) return;
    if (text[position] == '\n' || text[position] == '\r' || text[position] == '\f') {
        if (text[position++] == '\r' && position < text.size() && text[position] == '\n') ++position;
        return;
    }
    if (std::isxdigit(static_cast<unsigned char>(text[position]))) {
        unsigned code = 0, count = 0;
        while (position < text.size() && count < 6 && std::isxdigit(static_cast<unsigned char>(text[position]))) {
            unsigned char c = static_cast<unsigned char>(text[position++]);
            code = code * 16 + (std::isdigit(c) ? c - '0' : std::tolower(c) - 'a' + 10);
            ++count;
        }
        if (position < text.size() && space(static_cast<unsigned char>(text[position]))) {
            if (text[position++] == '\r' && position < text.size() && text[position] == '\n') ++position;
        }
        appendUtf8(output, code);
    } else output += text[position++];
}

// 讀取有引號 CSS 字串，保存來源位置與解碼後內容，拒絕未結束字串。
bool cssString(const std::string& text, std::size_t& position, LinkReference& link) {
    link.quote = text[position++];
    link.begin = position;
    std::string value;
    while (position < text.size() && text[position] != link.quote) {
        if (text[position] == '\\') cssEscape(text, position, value);
        else if (text[position] == '\n' || text[position] == '\r') return false;
        else value += text[position++];
    }
    if (position == text.size()) return false;
    link.length = position - link.begin;
    link.syntax = LinkSyntax::CssString;
    link.url = value;
    ++position;
    return true;
}

// 掃描 CSS url(...) 與 @import，產生資源引用；避開一般字串／註解中的假 URL。
std::vector<LinkReference> cssLinks(const std::string& text, const std::string& base) {
    std::vector<LinkReference> links;
    std::size_t position = 0;
    // 將 CSS 引用解析為絕對 URL，標記為資源並加入結果；忽略空白或不支援的引用。
    auto add = [&](LinkReference link) {
        if (trimSpace(link.url).empty()) return;
        link.url = absoluteReference(base, link.url);
        link.resource = true;
        if (!link.url.empty()) links.push_back(std::move(link));
    };
    while (position < text.size()) {
        cssWhitespace(text, position);
        if (position == text.size()) break;
        if (text[position] == '"' || text[position] == '\'') {
            LinkReference ignored;
            if (!cssString(text, position, ignored)) ++position;
            continue;
        }
        if (text[position] == '@' && lower(text.substr(position, 7)) == "@import" &&
            (position + 7 == text.size() || !std::isalnum(static_cast<unsigned char>(text[position + 7])))) {
            position += 7;
            cssWhitespace(text, position);
            if (position < text.size() && (text[position] == '"' || text[position] == '\'')) {
                LinkReference link;
                if (cssString(text, position, link)) add(std::move(link));
            }
            continue; // @import url(...) 由下方 url tokenizer 處理。
        }
        if (std::isalpha(static_cast<unsigned char>(text[position])) || text[position] == '_' || text[position] == '-') {
            auto start = position++;
            while (position < text.size() && (std::isalnum(static_cast<unsigned char>(text[position])) ||
                   text[position] == '_' || text[position] == '-')) ++position;
            if (lower(text.substr(start, position - start)) != "url") continue;
            cssWhitespace(text, position);
            if (position == text.size() || text[position] != '(') continue;
            ++position;
            cssWhitespace(text, position);
            if (position == text.size()) break;
            LinkReference link;
            bool valid = true;
            if (text[position] == '"' || text[position] == '\'') valid = cssString(text, position, link);
            else {
                link.begin = position;
                link.syntax = LinkSyntax::CssUnquoted;
                std::string value;
                while (position < text.size() && text[position] != ')' && !space(static_cast<unsigned char>(text[position]))) {
                    if (text[position] == '\\') cssEscape(text, position, value);
                    else if (text[position] == '"' || text[position] == '\'' || text[position] == '(') { valid = false; ++position; }
                    else value += text[position++];
                }
                link.length = position - link.begin;
                link.url = value;
            }
            cssWhitespace(text, position);
            if (valid && position < text.size() && text[position] == ')') add(std::move(link));
            if (position < text.size() && text[position] == ')') ++position;
        } else ++position;
    }
    return links;
}

struct Attribute {
    std::string name, value;
    SourceRange full, valueRange;
    char quote = 0;
    bool hasValue = false;
};
struct Tag {
    std::string name;
    std::vector<Attribute> attributes;
    std::size_t end = 0;
    SourceRange rawContent;
};

// 逐字掃描標籤與屬性，處理引號、註解與 script／style 等 raw content，記住來源位置。
std::vector<Tag> htmlTags(const std::string& text) {
    std::vector<Tag> tags;
    std::string folded = lower(text);
    std::size_t position = 0;
    while ((position = text.find('<', position)) != std::string::npos) {
        if (text.compare(position, 4, "<!--") == 0) {
            auto end = text.find("-->", position + 4);
            if (end == std::string::npos) break;
            position = end + 3;
            continue;
        }
        ++position;
        if (position == text.size()) break;
        if (!std::isalpha(static_cast<unsigned char>(text[position]))) {
            // closing tag / declaration：略過內容，但不把引號中的 > 誤當結束。
            char quote = 0;
            while (position < text.size()) {
                char c = text[position++];
                if (quote) { if (c == quote) quote = 0; }
                else if (c == '"' || c == '\'') quote = c;
                else if (c == '>') break;
            }
            continue;
        }
        Tag tag;
        auto start = position;
        while (position < text.size() && !space(static_cast<unsigned char>(text[position])) &&
               text[position] != '>' && text[position] != '/') ++position;
        tag.name = lower(text.substr(start, position - start));
        std::set<std::string> seen;
        while (position < text.size() && text[position] != '>') {
            if (space(static_cast<unsigned char>(text[position])) || text[position] == '/') { ++position; continue; }
            Attribute attribute;
            attribute.full.begin = position;
            start = position;
            while (position < text.size() && !space(static_cast<unsigned char>(text[position])) &&
                   text[position] != '=' && text[position] != '>' && text[position] != '/') ++position;
            if (start == position) { ++position; continue; }
            attribute.name = lower(text.substr(start, position - start));
            while (position < text.size() && space(static_cast<unsigned char>(text[position]))) ++position;
            if (position < text.size() && text[position] == '=') {
                attribute.hasValue = true;
                ++position;
                while (position < text.size() && space(static_cast<unsigned char>(text[position]))) ++position;
                if (position < text.size() && (text[position] == '"' || text[position] == '\'')) attribute.quote = text[position++];
                attribute.valueRange.begin = position;
                while (position < text.size() && (attribute.quote ? text[position] != attribute.quote :
                       (!space(static_cast<unsigned char>(text[position])) && text[position] != '>'))) ++position;
                attribute.valueRange.length = position - attribute.valueRange.begin;
                attribute.value = decodeEntities(text.substr(attribute.valueRange.begin, attribute.valueRange.length));
                if (attribute.quote && position < text.size()) ++position;
            } else attribute.valueRange.begin = position;
            attribute.full.length = position - attribute.full.begin;
            if (seen.insert(attribute.name).second) tag.attributes.push_back(std::move(attribute));
        }
        if (position == text.size()) break; // 未結束 tag 不當成有效引用。
        tag.end = ++position;
        if (tag.name == "script" || tag.name == "style" || tag.name == "textarea" || tag.name == "title") {
            auto end = position;
            while (true) {
                end = folded.find("</" + tag.name, end);
                if (end == std::string::npos) { end = text.size(); break; }
                auto after = end + tag.name.size() + 2;
                if (after == text.size() || text[after] == '>' || space(static_cast<unsigned char>(text[after]))) break;
                end = after;
            }
            tag.rawContent = {position, end - position};
            position = end;
        }
        tags.push_back(std::move(tag));
    }
    return tags;
}

// 查詢某個標籤的指定屬性，找不到回傳 nullptr。
const Attribute* attributeNamed(const Tag& tag, const std::string& name) {
    for (const auto& attribute : tag.attributes) if (attribute.name == name) return &attribute;
    return nullptr;
}

// 判斷 link 的 rel 清單是否包含 stylesheet／icon 等值。
bool relContains(const Tag& tag, const std::string& token) {
    auto rel = attributeNamed(tag, "rel");
    if (!rel) return false;
    auto value = " " + lower(rel->value) + " ";
    for (char& c : value) if (space(static_cast<unsigned char>(c))) c = ' ';
    return value.find(" " + token + " ") != std::string::npos;
}

// 解析 srcset 的候選 URL，保留其位置，略過 data URL。
std::vector<LinkReference> srcsetLinks(const std::string& text, const std::string& base) {
    std::vector<LinkReference> links;
    std::size_t position = 0;
    while (position < text.size()) {
        while (position < text.size() && (space(static_cast<unsigned char>(text[position])) || text[position] == ',')) ++position;
        auto start = position;
        bool data = lower(text.substr(position, 5)) == "data:";
        while (position < text.size() && !space(static_cast<unsigned char>(text[position])) && (data || text[position] != ',')) ++position;
        auto end = position;
        if (data && end > start && text[end - 1] == ',') continue;
        if (position > start && !data) {
            LinkReference link;
            link.begin = start; link.length = end - start;
            link.syntax = LinkSyntax::UrlList;
            link.resource = true;
            link.url = absoluteReference(base, text.substr(start, end - start));
            if (!link.url.empty()) links.push_back(std::move(link));
        }
        while (position < text.size() && text[position] != ',') ++position;
        if (position < text.size()) ++position;
    }
    return links;
}
} // namespace

// 優先依 MIME 判斷 HTML／CSS；只有缺少 MIME 或 application/octet-stream 時才用副檔名輔助，其餘視為 Binary。
DocumentKind documentKind(const std::string& contentType, const Url& url) {
    auto type = lower(trimSpace(contentType.substr(0, contentType.find(';'))));
    if (type == "text/html" || type == "application/xhtml+xml") return DocumentKind::Html;
    if (type == "text/css") return DocumentKind::Css;
    // 僅在 MIME 缺失或 generic 時，才以副檔名輔助。
    if (type.empty() || type == "application/octet-stream") {
        auto extension = lower(url.path.substr(url.path.rfind('.') == std::string::npos ? url.path.size() : url.path.rfind('.')));
        if (extension == ".htm" || extension == ".html") return DocumentKind::Html;
        if (extension == ".css") return DocumentKind::Css;
    }
    return DocumentKind::Binary;
}

// HTML 呼叫 tokenizer，處理 base、src／href／style／srcset 等；CSS 呼叫 cssLinks；Binary 回傳空文件。
ParsedDocument extractLinks(const std::string& source, DocumentKind kind, const Url& documentUrl) {
    ParsedDocument document;
    std::string base = documentUrl.str();
    if (kind == DocumentKind::Css) { document.references = cssLinks(source, base); return document; }
    if (kind != DocumentKind::Html) return document;
    auto tags = htmlTags(source);
    bool hasBase = false;
    for (const auto& tag : tags) {
        if (tag.name != "base") continue;
        if (auto href = attributeNamed(tag, "href")) {
            document.baseAttributes.push_back(href->full);
            if (!hasBase) {
                auto resolved = absoluteReference(base, href->value);
                if (!resolved.empty()) base = resolved;
                hasBase = true;
            }
        }
    }
    for (const auto& tag : tags) {
        if (tag.name == "base") continue;
        for (const auto& attribute : tag.attributes) {
            bool resource = false, reference = false;
            if (attribute.name == "src") {
                resource = tag.name == "img" || tag.name == "script" || tag.name == "iframe" || tag.name == "frame" ||
                           tag.name == "source" || tag.name == "audio" || tag.name == "video" || tag.name == "embed" || tag.name == "input";
                reference = resource;
            } else if (attribute.name == "href" || attribute.name == "xlink:href") {
                resource = (tag.name == "link" && (relContains(tag, "stylesheet") || relContains(tag, "icon"))) || tag.name == "image";
                reference = resource || tag.name == "a" || tag.name == "area" || tag.name == "link";
            } else if ((attribute.name == "poster" && tag.name == "video") ||
                       (attribute.name == "data" && tag.name == "object") ||
                       (attribute.name == "background" && (tag.name == "body" || tag.name == "table" || tag.name == "td")))
                reference = resource = true;
            else if (attribute.name == "action" && tag.name == "form") reference = true;

            if (reference && attribute.hasValue && (!resource || !trimSpace(attribute.value).empty())) {
                LinkReference link;
                link.begin = attribute.valueRange.begin; link.length = attribute.valueRange.length;
                link.url = absoluteReference(base, attribute.value);
                link.resource = resource; link.quote = attribute.quote;
                link.navigation = (tag.name == "a" || tag.name == "area") && attribute.name == "href";
                if (!link.url.empty()) document.references.push_back(std::move(link));
            }
            if (attribute.name == "style" || (attribute.name == "srcset" && (tag.name == "img" || tag.name == "source"))) {
                EmbeddedContent embedded;
                embedded.range = attribute.valueRange;
                embedded.source = attribute.value;
                embedded.htmlAttribute = true;
                embedded.quote = attribute.quote;
                embedded.references = attribute.name == "style" ? cssLinks(embedded.source, base) : srcsetLinks(embedded.source, base);
                document.embedded.push_back(std::move(embedded));
            }
        }
        if (tag.name == "style") {
            EmbeddedContent embedded;
            embedded.range = tag.rawContent;
            embedded.source = source.substr(embedded.range.begin, embedded.range.length);
            embedded.references = cssLinks(embedded.source, base);
            document.embedded.push_back(std::move(embedded));
        }
    }
    return document;
}

// 從一般與內嵌引用中收集 resource URL，交給 downloader 排同深度工作。
std::vector<std::string> resourceURLs(const ParsedDocument& document) {
    std::vector<std::string> result;
    // 收集這組 references 中標記為資源的 URL，供管理層排入同深度工作。
    auto append = [&](const std::vector<LinkReference>& references) {
        for (const auto& reference : references) if (reference.resource) result.push_back(reference.url);
    };
    append(document.references);
    for (const auto& embedded : document.embedded) append(embedded.references);
    return result;
}

// 收集標記 navigation 的連結；目前只有 a／area 的 href 參與一般深度遞迴。
std::vector<std::string> pageURLs(const ParsedDocument& document) {
    std::vector<std::string> result;
    for (const auto& reference : document.references)
        if (reference.navigation) result.push_back(reference.url);
    return result;
}

namespace {
struct Replacement { SourceRange range; std::string value; };

// 依來源位置排序後組成新文字，拒絕重疊／越界替換；不靠不斷改變原字串的位置來替換。
std::string replaceRanges(const std::string& source, std::vector<Replacement> replacements) {
    // 排序 callback 比較來源起點，讓替換依原稿位置前進而不破壞後續座標。
    std::sort(replacements.begin(), replacements.end(), [](const auto& a, const auto& b) { return a.range.begin < b.range.begin; });
    std::string output;
    std::size_t position = 0;
    for (const auto& replacement : replacements) {
        if (replacement.range.begin < position || replacement.range.begin > source.size() ||
            replacement.range.length > source.size() - replacement.range.begin)
            throw std::runtime_error("Overlapping or invalid source replacement.");
        output.append(source, position, replacement.range.begin - position);
        output += replacement.value;
        position = replacement.range.begin + replacement.range.length;
    }
    output.append(source, position, source.size() - position);
    return output;
}

// 重新編碼 HTML 屬性中的 &、引號、尖括號。
std::string htmlEscape(const std::string& value) {
    std::string output;
    for (char c : value) {
        if (c == '&') output += "&amp;";
        else if (c == '"') output += "&quot;";
        else if (c == '\'') output += "&#39;";
        else if (c == '<') output += "&lt;";
        else if (c == '>') output += "&gt;";
        else output += c;
    }
    return output;
}

// escape CSS 引號與反斜線。
std::string cssQuote(const std::string& value, char quote) {
    std::string output;
    for (char c : value) {
        if (c == '\\' || c == quote) output += '\\';
        output += c;
    }
    return output;
}
} // namespace

// 依成功檔案 mapping 產生相對路徑，改寫一般／內嵌引用，移除 base href 屬性，回傳新文字。
std::string rewriteLinks(const std::string& source, const ParsedDocument& document,
                         const std::filesystem::path& localPath,
                         const std::map<std::string, std::filesystem::path>& completed) {
    // 依成功物件對照表改寫單一引用，保留 fragment，並依 HTML／CSS 語法處理引號與跳脫。
    auto rewritten = [&](const LinkReference& link) {
        auto hash = link.url.find('#');
        auto target = link.url.substr(0, hash);
        std::string value = link.url;
        auto found = completed.find(target);
        if (found != completed.end()) {
            auto relative = found->second.lexically_relative(localPath.parent_path());
            if (relative.empty()) throw std::runtime_error("Cannot create offline relative path.");
            value = relative.generic_u8string();
            if (hash != std::string::npos) value += link.url.substr(hash);
        }
        if (link.syntax == LinkSyntax::HtmlAttribute) {
            value = htmlEscape(value);
            if (!link.quote) value = '"' + value + '"';
        } else if (link.syntax == LinkSyntax::CssString) value = cssQuote(value, link.quote);
        else if (link.syntax == LinkSyntax::CssUnquoted) value = '"' + cssQuote(value, '"') + '"';
        return value;
    };
    std::vector<Replacement> replacements;
    for (const auto& link : document.references) replacements.push_back({{link.begin, link.length}, rewritten(link)});
    for (const auto& embedded : document.embedded) {
        if (embedded.references.empty()) continue;
        std::vector<Replacement> inner;
        for (const auto& link : embedded.references) inner.push_back({{link.begin, link.length}, rewritten(link)});
        auto value = replaceRanges(embedded.source, std::move(inner));
        if (embedded.htmlAttribute) {
            value = htmlEscape(value);
            if (!embedded.quote) value = '"' + value + '"';
        }
        replacements.push_back({embedded.range, std::move(value)});
    }
    for (const auto& range : document.baseAttributes) replacements.push_back({range, ""});
    if (replacements.empty()) return source;
    return replaceRanges(source, std::move(replacements));
}
