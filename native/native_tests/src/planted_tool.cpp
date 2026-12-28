// Test helper: stands in for a planted fake tool (git.exe, node.exe, ...)
// that VibeZoo must NEVER execute. When run it drops PLANTED_MARKER.txt in
// its current directory and exits 0.
#include <cstdio>
#include <filesystem>
#include <string>

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    std::error_code ec;
    const std::filesystem::path marker = std::filesystem::current_path(ec) / "PLANTED_MARKER.txt";
    std::FILE* f = std::fopen(marker.string().c_str(), "wb");
    if (f != nullptr) {
        std::fputs("PLANTED", f);
        std::fclose(f);
    }
    return 0;
}
