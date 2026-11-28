#include "state.h"
#include <iostream>

// 模擬原子 rename 後尚未更新 manifest、以及 Restart 中途終止的落盤狀態。
int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4) return 1;
    try {
        Config config;
        config.url = std::filesystem::path(argv[1]).u8string();
        config.outputDir = argv[2];
        config.mode = RunMode::Resume;
        TaskSession session(config, [] { return RunMode::Resume; });
        if (std::wstring(argv[3]) == L"rename") {
            auto& task = session.state.tasks.at(config.url);
            auto part = task.file->path; part += L".part";
            task.writing = SavedWrite{SavedFile{part, task.file->stamp}, task.file->path, WriteKind::Rewrite, true};
            task.file->stamp.indexLow ^= 1; // 模擬舊正式檔的 identity，實體已是新 .part rename 的檔案。
        } else session.state.restarting = true;
        session.save(session.state.elapsed, session.state.totalReceived);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
