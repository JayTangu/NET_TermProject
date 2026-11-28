#pragma once
#include "common.h"
#include "parser.h"

std::string normalizeFileType(std::string type);
std::uint64_t parseSize(const std::string& text);
bool matchesType(const Config& config, const ResponseMeta& response, const Url& url);
bool matchesSize(const Config& config, std::uint64_t size);
