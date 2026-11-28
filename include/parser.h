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

    std::string authority() const;
    std::string target() const;
    std::string str() const;
};

Url parseURL(const std::string& input);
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

DocumentKind documentKind(const std::string& contentType, const Url& url);
ParsedDocument extractLinks(const std::string& source, DocumentKind kind, const Url& documentUrl);
std::vector<std::string> resourceURLs(const ParsedDocument& document);
std::vector<std::string> pageURLs(const ParsedDocument& document);
std::string rewriteLinks(const std::string& source, const ParsedDocument& document,
                         const std::filesystem::path& localPath,
                         const std::map<std::string, std::filesystem::path>& completed);
