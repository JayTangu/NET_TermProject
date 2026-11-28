#include "parser.h"
#include <functional>
#include <iostream>
#include <stdexcept>

void equal(const std::string& actual, const std::string& expected) {
    if (actual != expected) throw std::runtime_error(actual + " != " + expected);
}
void rejects(const std::function<void()>& action) {
    try { action(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Expected URL rejection.");
}

int main() {
    try {
        equal(parseURL("HTTP://Example.COM:80/a/./b/../c?x=1#tag").str(), "http://example.com/a/c?x=1");
        equal(parseURL("http://example.com").str(), "http://example.com/");
        equal(parseURL("http://example.com?").str(), "http://example.com/?");
        equal(parseURL("http://example.com/a//b").path, "/a//b");
        equal(parseURL("http://example.com/a/..").path, "/");
        equal(parseURL("http://example.com/../../a").path, "/a");
        equal(parseURL("http://example.com/%2e%2e/x").path, "/%2e%2e/x");
        equal(parseURL("http://[::1]:8080/test").authority(), "[::1]:8080");
        Url base = parseURL("http://example.com/a/b/c?old");
        equal(resolveURL(base, "../image.jpg#photo").str(), "http://example.com/a/image.jpg");
        equal(resolveURL(base, "?new").str(), "http://example.com/a/b/c?new");
        equal(resolveURL(base, "#anchor").str(), base.str());
        equal(resolveURL(base, "").str(), base.str());
        equal(resolveURL(base, "/root").str(), "http://example.com/root");
        equal(resolveURL(base, "//OTHER.com/x").str(), "http://other.com/x");
        equal(resolveURL(base, "./").str(), "http://example.com/a/b/");
        for (const auto& invalid : {"https://example.com/", "file:///x", "http:///x", "http://u@h/x",
                                   "http://host:0/", "http://host:65536/", "http://host:/",
                                   "http://host:12x/", "http://host/a b", "http://host/\\x",
                                   "http://host/%2", "http://host/%gg", "http://host/\r\nX:yes"})
            rejects([&] { parseURL(invalid); });
        rejects([&] { resolveURL(base, "javascript:alert(1)"); });
        rejects([&] { resolveURL(base, "https://example.com/"); });
        std::cout << "URL unit checks passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
