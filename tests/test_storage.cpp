#include "storage.h"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

std::string readFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), {});
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 2) return 1;
    try {
        std::filesystem::path output(argv[1]);
        FileDownload owned(output, parseURL("http://example.com/owned.html"), "text/html");
        owned.write("original", 8);
        owned.commit();
        owned.rewrite("rewritten content");
        if (readFile(owned.path()) != "rewritten content" || owned.bytes() != 17)
            throw std::runtime_error("Owned rewrite or saved-byte count is wrong.");
        auto previous = owned.path();
        owned.relocate(output / L"shallower");
        if (std::filesystem::exists(previous) || readFile(owned.path()) != "rewritten content" || owned.bytes() != 17)
            throw std::runtime_error("Relocation lost data or byte count.");
        owned.rewrite("after move");
        if (readFile(owned.path()) != "after move") throw std::runtime_error("Relocated ownership was lost.");
        FileDownload collision(output / L"collision", parseURL("http://example.com/owned.html"), "text/html");
        collision.write("keep", 4);
        collision.commit();
        bool collisionRefused = false;
        try { owned.relocate(output / L"collision"); }
        catch (const std::runtime_error&) { collisionRefused = true; }
        if (!collisionRefused || readFile(collision.path()) != "keep" || readFile(owned.path()) != "after move")
            throw std::runtime_error("Relocation overwrote an existing file.");

        FileDownload replaced(output, parseURL("http://example.com/replaced.html"), "text/html");
        replaced.write("original", 8);
        replaced.commit();
        auto moved = replaced.path();
        moved += L".moved";
        std::filesystem::rename(replaced.path(), moved);
        { std::ofstream foreign(replaced.path(), std::ios::binary); foreign << "user data"; }
        bool refused = false;
        try { replaced.rewrite("must not overwrite user data"); }
        catch (const std::runtime_error&) { refused = true; }
        if (!refused || readFile(replaced.path()) != "user data" || readFile(moved) != "original")
            throw std::runtime_error("A replaced file was not protected.");
        refused = false;
        try { replaced.relocate(output / L"foreign"); }
        catch (const std::runtime_error&) { refused = true; }
        if (!refused || readFile(replaced.path()) != "user data")
            throw std::runtime_error("Relocation moved a foreign replacement file.");
        std::cout << "Owned rewrite and replacement identity checks passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
