// VibeZoo native -- SOLE OS boundary API.
// Everything above this header speaks UTF-8 std::string / std::filesystem::path.
// Win32 implementation in platform_win32.cpp, POSIX in platform_posix.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vibezoo::platform {

// ---------------------------------------------------------------------------
// Streams & diagnostics
// ---------------------------------------------------------------------------

// Must be the VERY FIRST call of wmain/main. UTF-8 console codepage and,
// only for non-TTY fds, _O_BINARY so LF-only NDJSON flows over pipes.
void prepare_standard_streams();

// True when VIBEZOO_DEBUG=1. Debug diagnostics must carry the "[INFO] " prefix.
bool is_debug();

// ---------------------------------------------------------------------------
// UTF conversion (Win32 uses UTF-16 internally; POSIX is identity)
// ---------------------------------------------------------------------------
std::wstring utf8_to_utf16(std::string_view utf8);
std::string utf16_to_utf8(std::wstring_view utf16);

// Legacy codepage -> UTF-8 (FIX-053 POSIX parity). codepage uses Windows
// numbering (949, 932, 51932, 936, 54936, 950, 1252). Strict: any invalid
// input byte fails the whole conversion (MB_ERR_INVALID_CHARS parity).
// Empty input yields an empty result and returns true.
bool legacy_codepage_to_utf8(unsigned codepage, std::string_view input, std::string& out);

std::filesystem::path path_from_utf8(std::string_view utf8);
std::string path_to_utf8(const std::filesystem::path& path);

std::filesystem::path path_for_io(const std::filesystem::path& path);

std::string last_os_error_text();

// ---------------------------------------------------------------------------
// Time / environment / paths
// ---------------------------------------------------------------------------
std::int64_t now_epoch_ms();

// Reads an environment variable as UTF-8 (empty -> nullopt).
std::optional<std::string> getenv_utf8(const char* name);

// %USERPROFILE% (Windows) / $HOME (POSIX).
std::filesystem::path home_dir();

// Canonical VIBEZOO_HOME: %VIBEZOO_HOME% else %USERPROFILE%\.vibezoo (~/ .vibezoo).
std::filesystem::path vibezoo_home();

// Directory containing the running executable.
std::filesystem::path executable_dir();

// Zoo Code globalStorage settings directories (where mcp_settings.json lives),
// honoring zoo-code.customStoragePath in User/settings.json.
// Returns the settings dirs (User/globalStorage/zoocodeorganization.zoo-code/settings
// or <customStoragePath>/settings), one per discovered VS Code user dir.
std::vector<std::filesystem::path> vscode_user_dirs();

// True when a path contains no ASCII space/tab and no cmd.exe metacharacters
// (& | ^ % ( ) < > ! ; , = ").
bool is_cmd_safe_path(const std::filesystem::path& p);

// GetShortPathNameW 8.3 alias; nullopt when 8.3 names are disabled or on error.
std::optional<std::wstring> short_path_name(const std::filesystem::path& p);

// ---------------------------------------------------------------------------
// Files (UTF-8 paths, atomic writes)
// ---------------------------------------------------------------------------

// Writes text atomically: sibling temp "<name>.tmp.<pid>.<seq>" then rename.
// Retries the rename with 6x backoff (10/20/40/80/160/320 ms) on Windows
// OneDrive lock errors (ACCESS_DENIED / SHARING_VIOLATION / LOCK_VIOLATION).
// Creates parent directories as needed. Returns false on failure.
bool atomic_write_text(const std::filesystem::path& target, std::string_view contents);

// Reads a whole file as UTF-8 text (BOM tolerated); nullopt on any error or
// when the file size exceeds max_bytes.
std::optional<std::string> read_file_text(const std::filesystem::path& p, std::size_t max_bytes);

// Reads a whole file as raw bytes; nullopt on any error or when the file size
// exceeds max_bytes (decompression-bomb guard).
std::optional<std::vector<std::uint8_t>> read_file_bytes(const std::filesystem::path& p,
                                                         std::size_t max_bytes);

// best-effort canonicalization: std::filesystem::weakly_canonical with a
// lexical fallback so non-existent paths still normalize cleanly.
std::filesystem::path canonical_or_lexical(const std::filesystem::path& p);

// ---------------------------------------------------------------------------
// Libraries / credentials / shell services
// ---------------------------------------------------------------------------

// LoadLibraryExW(name, LOAD_LIBRARY_SEARCH_SYSTEM32) -- CWE-427 safe DLL load.
// Returns an opaque handle (HMODULE on Windows), nullptr on failure.
void* load_system_library(const char* ascii_name);

// Reads the EXA_API_KEY OS credential (Windows: CredReadW "VibeZoo:EXA_API_KEY").
std::optional<std::string> read_credential_exa_key();

// Moves a file to the OS Recycle Bin (SHFileOperationW FOF_ALLOWUNDO). No rm -rf.
bool move_to_recycle_bin(const std::filesystem::path& p);

// Captures the full virtual screen via BitBlt and encodes PNG bytes.
// (Primitive needed by vz_whiteboard capture; implemented here per Phase 1.)
bool capture_screen_png(std::vector<std::uint8_t>& out_png);

// ---------------------------------------------------------------------------
// Sibling advisory lock (LockFileEx on Windows) with timeout.
// ---------------------------------------------------------------------------
class FileLock {
public:
    // Blocks up to timeout_ms to acquire <lock_path>. lock_path is the lock
    // FILE path itself (callers pass e.g. registry.json.lock).
    explicit FileLock(const std::filesystem::path& lock_path, int timeout_ms = 500);
    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    bool acquired() const;

private:
    void* handle_ = nullptr;  // HMODULE/HANDLE kept opaque to avoid windows.h here
    bool acquired_ = false;
};

}  // namespace vibezoo::platform
