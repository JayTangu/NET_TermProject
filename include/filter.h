#pragma once
#include "common.h"
#include "parser.h"

// 移除開頭的點、轉小寫，將 jpeg→jpg、htm→html、all→空字串；檢查長度與字元。
std::string normalizeFileType(std::string type);
// 解析整數與 B／KB／MB／GB 單位，KB=1024，檢查數值與乘法溢位，回傳 bytes。
std::uint64_t parseSize(const std::string& text);
// 無類型條件就通過；先查 Content-Type 對照表，無對應時以 URL 副檔名輔助。
bool matchesType(const Config& config, const ResponseMeta& response, const Url& url);
// 同時檢查 size > minSize 與 size <= maxSize，未設定的一邊不限制。
bool matchesSize(const Config& config, std::uint64_t size);
