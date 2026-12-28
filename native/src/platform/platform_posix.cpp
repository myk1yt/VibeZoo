// VibeZoo native -- POSIX platform stub.
// Windows is the Phase-1 target; every non-trivial entry reports failure honestly
// instead of pretending to work. Real implementations land with Phase 3/4.
#include "platform.hpp"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>

namespace vibezoo::platform {

void prepare_standard_streams() {
    // POSIX: no codepage/_O_BINARY work needed; pipes are already binary-clean.
}

bool is_debug() {
    const char* v = std::getenv("VIBEZOO_DEBUG");
    return v != nullptr && std::string_view(v) == "1";
}

std::wstring utf8_to_utf16(std::string_view utf8) {
    return std::wstring(utf8.begin(), utf8.end());  // stub: byte-widening placeholder
}

std::string utf16_to_utf8(std::wstring_view utf16) {
    return std::string(utf16.begin(), utf16.end());  // stub
}

std::filesystem::path path_from_utf8(std::string_view utf8) {
    return std::filesystem::path(std::string(utf8));
}

std::string path_to_utf8(const std::filesystem::path& path) { return path.string(); }

std::filesystem::path path_for_io(const std::filesystem::path& path) { return path; }

std::string last_os_error_text() { return std::generic_category().message(errno); }

std::int64_t now_epoch_ms() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

std::optional<std::string> getenv_utf8(const char* name) {
    const char* v = std::getenv(name);
    if (v == nullptr || *v == '\0') return std::nullopt;
    return std::string(v);
}

std::filesystem::path home_dir() {
    if (const auto v = getenv_utf8("HOME"); v) return std::filesystem::path(*v);
    return std::filesystem::current_path();
}

std::filesystem::path vibezoo_home() {
    if (const auto v = getenv_utf8("VIBEZOO_HOME"); v) return std::filesystem::path(*v);
    return home_dir() / ".vibezoo";
}

std::filesystem::path executable_dir() {
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical("/proc/self/exe", ec);
    if (!ec) return canon.parent_path();
    return std::filesystem::current_path();
}

std::vector<std::filesystem::path> vscode_user_dirs() {
    // macOS/Linux discovery lands with the Phase-4 installer.
    return {};
}

bool is_cmd_safe_path(const std::filesystem::path&) { return true; }

std::optional<std::wstring> short_path_name(const std::filesystem::path&) { return std::nullopt; }

bool atomic_write_text(const std::filesystem::path& target, std::string_view contents) {
    std::error_code ec;
    const auto parent = target.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    // POSIX placeholder: direct rename-based atomic write (no backoff needed).
    const auto tmp = target.parent_path() /
                     (target.filename().string() + ".tmp.posix");
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        ofs.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        if (!ofs) return false;
    }
    std::filesystem::rename(tmp, target, ec);
    return !ec;
}

std::optional<std::string> read_file_text(const std::filesystem::path& p, std::size_t max_bytes) {
    auto bytes = read_file_bytes(p, max_bytes);
    if (!bytes) return std::nullopt;
    return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

std::optional<std::vector<std::uint8_t>> read_file_bytes(const std::filesystem::path& p,
                                                         std::size_t max_bytes) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(p, ec);
    if (ec || size > max_bytes) return std::nullopt;
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return std::nullopt;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size));
    ifs.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    if (!ifs && !ifs.eof()) return std::nullopt;
    return out;
}

std::filesystem::path canonical_or_lexical(const std::filesystem::path& p) {
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(p, ec);
    if (!ec) return canon;
    return p.lexically_normal();
}

void* load_system_library(const char*) { return nullptr; }

std::optional<std::string> read_credential_exa_key() {
    return std::nullopt;  // Keychain/libsecret wrapper lands with Phase 3 (vz_web)
}

bool move_to_recycle_bin(const std::filesystem::path&) { return false; }

bool capture_screen_png(std::vector<std::uint8_t>&) {
    return false;  // grim/scrot backend lands with Phase 3
}

FileLock::FileLock(const std::filesystem::path&, int) {
    // flock-based lock lands with Phase 3/4; POSIX Phase-1 tools never RMW.
}

FileLock::~FileLock() = default;

bool FileLock::acquired() const { return false; }

}  // namespace vibezoo::platform
