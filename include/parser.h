#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <vector>

struct Url {
    std::string scheme = "http";
    std::string host;       // 不含 IPv6 方括號，host 一律小寫。
    unsigned short port = 80;
    std::string path;
    std::string query;      // 包含 ?；空 query 與沒有 query 保持不同。
    bool ipv6 = false;

    // 回傳 host 與必要的 port；IPv6 host 加回方括號。
    std::string authority() const;
    // 回傳 path + query，供 GET request target 使用。
    std::string target() const;
    // 將欄位組成正規化完整 URL，供 map／去重使用。
    std::string str() const;
};

// 對下載入口使用的 HTTP URL parser；不容許 HTTPS 下載。
Url parseURL(const std::string& input);
// 解析 HTTP redirect 等相對 URL，處理 /、../、query、//host 等情況。
Url resolveURL(const Url& base, const std::string& reference);

enum class DocumentKind { Binary, Html, Css };
enum class LinkSyntax { HtmlAttribute, CssString, CssUnquoted, UrlList };

struct LinkReference {
    std::size_t begin = 0, length = 0;
    std::string url; // 已解 entity/escape 並解析為 absolute URL，包含適用 fragment。
    bool resource = false;
    bool navigation = false; // 僅 a/area 的 href 參與一般網頁遞迴；form action 等只改寫。
    LinkSyntax syntax = LinkSyntax::HtmlAttribute;
    char quote = 0;
};

struct SourceRange { std::size_t begin = 0, length = 0; };

// style attribute 先解 HTML entity 再解析 CSS；offset 使用各自 source 的位置。
struct EmbeddedContent {
    SourceRange range;
    std::string source;
    bool htmlAttribute = false;
    char quote = 0;
    std::vector<LinkReference> references;
};

struct ParsedDocument {
    std::vector<LinkReference> references;
    std::vector<EmbeddedContent> embedded;
    std::vector<SourceRange> baseAttributes;
};

// 優先依 MIME 判斷 HTML／CSS；只有缺少 MIME 或 application/octet-stream 時才用副檔名輔助，其餘視為 Binary。
DocumentKind documentKind(const std::string& contentType, const Url& url);
// HTML 呼叫 tokenizer，處理 base、src／href／style／srcset 等；CSS 呼叫 cssLinks；Binary 回傳空文件。
ParsedDocument extractLinks(const std::string& source, DocumentKind kind, const Url& documentUrl);
// 從一般與內嵌引用中收集 resource URL，交給 downloader 排同深度工作。
std::vector<std::string> resourceURLs(const ParsedDocument& document);
// 收集標記 navigation 的連結；目前只有 a／area 的 href 參與一般深度遞迴。
std::vector<std::string> pageURLs(const ParsedDocument& document);
// 依成功檔案 mapping 產生相對路徑，改寫一般／內嵌引用，移除 base href 屬性，回傳新文字。
std::string rewriteLinks(const std::string& source, const ParsedDocument& document,
                         const std::filesystem::path& localPath,
                         const std::map<std::string, std::filesystem::path>& completed);
