#pragma once
#include "common.h"

// 無參數進互動模式，否則讀命令列；檢查未知、重複、缺少值、互斥模式與大小範圍，正規化 URL，回傳 Config。
Config parseArguments(int argc, wchar_t* argv[]);
// 顯示支援選項、預設值、深度與篩選規則。
void showUsage();
// 詢問 resume 或 restart；無效回答不會自動選擇刪除。
RunMode askSavedTaskAction();
