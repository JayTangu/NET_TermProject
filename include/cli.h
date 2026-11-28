#pragma once
#include "common.h"

Config parseArguments(int argc, wchar_t* argv[]);
void showUsage();
RunMode askSavedTaskAction();
