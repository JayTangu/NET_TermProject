CXX := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -Wpedantic -O2 -Iinclude
# 靜態連結 MinGW runtime，執行檔仍使用 Windows 內建 ws2_32.dll。
LDFLAGS := -municode -static -static-libgcc -static-libstdc++
LDLIBS := -lws2_32
SRC := $(wildcard src/*.cpp)
HEADERS := $(wildcard include/*.h)
TARGET := downloader.exe

.PHONY: all test
all: $(TARGET)

$(TARGET): $(SRC) $(HEADERS)
	$(CXX) $(CXXFLAGS) $(SRC) -o $@ $(LDFLAGS) $(LDLIBS)

test: $(TARGET)
	python tests/test_phase1.py
	python tests/test_phase2.py
	python tests/test_phase3.py
	python tests/test_phase4.py
	python tests/test_phase5.py
	python tests/test_phase6.py
