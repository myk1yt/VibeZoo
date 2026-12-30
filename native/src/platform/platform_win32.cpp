// VibeZoo native -- Win32 implementation of the platform OS boundary.
#include "platform.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <system_error>
#include <thread>

#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#include <wincred.h>

#include "nlohmann/json.hpp"

#include "platform/crypto_hash.hpp"

#pragma warning(push)
#pragma warning(disable : 4668)  // stb headers probe undefined macros
#include "stb/stb_image_write.h"
#pragma warning(pop)

namespace vibezoo::platform {

namespace {

std::wstring widen(const std::filesystem::path& p) { return p.native(); }

bool is_lock_error(DWORD err) {
    return err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION ||
           err == ERROR_LOCK_VIOLATION;
}

// Strips // and /* */ comments outside string literals (JSONC-tolerant).
std::string strip_jsonc(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (in_string) {
            out.push_back(c);
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') {
            in_string = true;
            out.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '/') {
            while (i < in.size() && in[i] != '\n') ++i;
            if (i < in.size()) out.push_back('\n');
            continue;
        }
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '*') {
            i += 2;
            while (i + 1 < in.size() && !(in[i] == '*' && in[i + 1] == '/')) ++i;
            i += 1;  // land on '/'
            continue;
        }
        out.push_back(c);
    }
    return out;
}

// Strips trailing commas outside string literals (e.g. `{"a": 1,}`).
std::string strip_json_trailing_commas(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (in_string) {
            out.push_back(c);
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') {
            in_string = true;
            out.push_back(c);
            continue;
        }
        if (c == ',') {
            std::size_t j = i + 1;
            while (j < in.size() &&
                   (in[j] == ' ' || in[j] == '\t' || in[j] == '\r' || in[j] == '\n')) {
                ++j;
            }
            if (j < in.size() && (in[j] == '}' || in[j] == ']')) {
                continue;
            }
        }
        out.push_back(c);
    }
    return out;
}

std::optional<std::string> read_settings_custom_storage(const std::filesystem::path& user_dir) {
    const auto settings_path = user_dir / L"settings.json";
    const auto text = read_file_text(settings_path, 4 * 1024 * 1024);
    if (!text) return std::nullopt;
    std::string stripped = strip_json_trailing_commas(strip_jsonc(*text));
    // strip a UTF-8 BOM that survived read_file_text
    if (stripped.size() >= 3 && static_cast<unsigned char>(stripped[0]) == 0xEF &&
        static_cast<unsigned char>(stripped[1]) == 0xBB &&
        static_cast<unsigned char>(stripped[2]) == 0xBF) {
        stripped.erase(0, 3);
    }
    try {
        const nlohmann::ordered_json j = nlohmann::ordered_json::parse(stripped, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return std::nullopt;
        const auto it = j.find("zoo-code.customStoragePath");
        if (it == j.end() || !it->is_string()) return std::nullopt;
        return it->get<std::string>();
    } catch (...) {
        return std::nullopt;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
void prepare_standard_streams() {
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);
    if (::_isatty(::_fileno(stdin)) == 0) ::_setmode(::_fileno(stdin), _O_BINARY);
    if (::_isatty(::_fileno(stdout)) == 0) ::_setmode(::_fileno(stdout), _O_BINARY);
    if (::_isatty(::_fileno(stderr)) == 0) ::_setmode(::_fileno(stderr), _O_BINARY);
}

bool is_debug() {
    const char* v = std::getenv("VIBEZOO_DEBUG");
    return v != nullptr && std::string_view(v) == "1";
}

// ---------------------------------------------------------------------------
std::wstring utf8_to_utf16(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int len = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                          static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

std::string utf16_to_utf8(std::wstring_view utf16) {
    if (utf16.empty()) return {};
    const int len = ::WideCharToMultiByte(CP_UTF8, 0, utf16.data(),
                                          static_cast<int>(utf16.size()), nullptr, 0, nullptr,
                                          nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), out.data(),
                          len, nullptr, nullptr);
    return out;
}

std::filesystem::path path_from_utf8(std::string_view utf8) {
    return std::filesystem::path(utf8_to_utf16(utf8));
}

bool legacy_codepage_to_utf8(unsigned codepage, std::string_view input, std::string& out) {
    out.clear();
    if (input.empty()) return true;
    if (input.size() > static_cast<std::size_t>(0x7FFFFFFF)) return false;
    const int size = static_cast<int>(input.size());
    const int needed = ::MultiByteToWideChar(codepage, MB_ERR_INVALID_CHARS, input.data(), size,
                                             nullptr, 0);
    if (needed <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    if (::MultiByteToWideChar(codepage, MB_ERR_INVALID_CHARS, input.data(), size, wide.data(),
                              needed) <= 0) {
        return false;
    }
    out = utf16_to_utf8(wide);
    return !out.empty();
}

std::string path_to_utf8(const std::filesystem::path& path) {
    return utf16_to_utf8(path.native());
}

std::filesystem::path path_for_io(const std::filesystem::path& path) {
    if (path.empty()) return path;
    std::wstring raw = path.native();
    std::replace(raw.begin(), raw.end(), L'/', L'\\');
    if (raw.rfind(L"\\\\?\\", 0) == 0 || raw.rfind(L"\\\\.\\", 0) == 0) {
        return std::filesystem::path(raw);
    }
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    std::wstring wide = (ec ? path : absolute).lexically_normal().native();
    std::replace(wide.begin(), wide.end(), L'/', L'\\');
    if (wide.rfind(L"\\\\?\\", 0) == 0 || wide.rfind(L"\\\\.\\", 0) == 0) {
        return std::filesystem::path(wide);
    }
    if (wide.rfind(L"\\\\", 0) == 0) {
        // UNC \\server\share\... -> \\?\UNC\server\share\...
        return std::filesystem::path(L"\\\\?\\UNC\\" + wide.substr(2));
    }
    if (wide.size() >= 240) {
        return std::filesystem::path(L"\\\\?\\" + wide);
    }
    return std::filesystem::path(wide);
}

std::string last_os_error_text() {
    const DWORD code = ::GetLastError();
    wchar_t* buffer = nullptr;
    const DWORD n = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::string text;
    if (buffer != nullptr) {
        if (n != 0) text = utf16_to_utf8(std::wstring_view(buffer, n));
        ::LocalFree(buffer);
    }
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
        text.pop_back();
    }
    if (text.empty()) text = "Win32 error";
    return text + " (" + std::to_string(code) + ")";
}

// ---------------------------------------------------------------------------
std::int64_t now_epoch_ms() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

std::optional<std::string> getenv_utf8(const char* name) {
    const std::wstring wide_name = utf8_to_utf16(name);
    DWORD needed = ::GetEnvironmentVariableW(wide_name.c_str(), nullptr, 0);
    if (needed == 0) return std::nullopt;
    std::wstring value(needed, L'\0');
    const DWORD written = ::GetEnvironmentVariableW(wide_name.c_str(), value.data(), needed);
    if (written == 0 || written >= needed) return std::nullopt;
    value.resize(written);
    return utf16_to_utf8(value);
}

std::filesystem::path home_dir() {
    if (const auto v = getenv_utf8("USERPROFILE"); v) return path_from_utf8(*v);
    if (const auto v = getenv_utf8("HOMEDRIVE"); v) {
        if (const auto p = getenv_utf8("HOMEPATH"); p) {
            return path_from_utf8(*v) / path_from_utf8(*p);
        }
    }
    return std::filesystem::current_path();
}

std::filesystem::path vibezoo_home() {
    if (const auto v = getenv_utf8("VIBEZOO_HOME")) {
        constexpr std::string_view kWhitespace = " \t\n\r\f\v";
        const std::string_view value = *v;
        const std::size_t first = value.find_first_not_of(kWhitespace);
        if (first != std::string_view::npos) {
            const std::size_t last = value.find_last_not_of(kWhitespace);
            return path_from_utf8(value.substr(first, last - first + 1));
        }
    }
    return home_dir() / L".vibezoo";
}

std::filesystem::path executable_dir() {
    std::wstring buffer(32768, L'\0');
    const DWORD len = ::GetModuleFileNameW(nullptr, buffer.data(), 32768);
    buffer.resize(len);
    const std::filesystem::path self(buffer);
    std::error_code ec;
    const auto parent = self.parent_path();
    const auto canon = std::filesystem::weakly_canonical(parent, ec);
    return ec ? parent : canon;
}

std::vector<std::filesystem::path> vscode_user_dirs() {
    // Returns the Zoo Code globalStorage SETTINGS dirs (not the User dirs),
    // honoring zoo-code.customStoragePath per blueprint §7.3.
    std::vector<std::filesystem::path> result;
    wchar_t* appdata = nullptr;
    size_t appdata_len = 0;
    _wdupenv_s(&appdata, &appdata_len, L"APPDATA");
    if (appdata == nullptr) return result;
    const std::filesystem::path roaming(appdata);
    free(appdata);

    const std::vector<std::filesystem::path> user_dirs = {
        roaming / L"Code" / L"User",
        roaming / L"Code - Insiders" / L"User",
    };
    constexpr std::wstring_view kZooSettingsRel =
        L"globalStorage\\zoocodeorganization.zoo-code\\settings";

    for (const auto& user_dir : user_dirs) {
        std::filesystem::path settings_dir;
        if (const auto custom = read_settings_custom_storage(user_dir); custom && !custom->empty()) {
            settings_dir = path_from_utf8(*custom) / L"settings";
        } else {
            settings_dir = user_dir / kZooSettingsRel;
        }
        result.push_back(settings_dir);
    }
    return result;
}

bool is_cmd_safe_path(const std::filesystem::path& p) {
    const std::string s = path_to_utf8(p);
    if (s.find_first_of(" \t") != std::string::npos) return false;
    return s.find_first_of("&|^%()<>!;,=\"") == std::string::npos;
}

std::optional<std::wstring> short_path_name(const std::filesystem::path& p) {
    const std::wstring wide = widen(path_for_io(p));
    const DWORD len = ::GetShortPathNameW(wide.c_str(), nullptr, 0);
    if (len == 0) return std::nullopt;
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    const DWORD written = ::GetShortPathNameW(wide.c_str(), out.data(), len);
    if (written == 0 || written >= len) return std::nullopt;
    out.resize(written);
    return out;
}

// ---------------------------------------------------------------------------
namespace {

bool write_all(HANDLE h, std::string_view contents) {
    const char* data = contents.data();
    std::size_t remaining = contents.size();
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, 1u << 30));
        DWORD written = 0;
        if (::WriteFile(h, data, chunk, &written, nullptr) == 0 || written == 0) return false;
        data += written;
        remaining -= written;
    }
    return true;
}

}  // namespace

bool atomic_write_text(const std::filesystem::path& target, std::string_view contents) {
    std::error_code ec;
    const auto parent = target.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(path_for_io(parent), ec);

    const auto pid = ::GetCurrentProcessId();
    const std::filesystem::path io_target = path_for_io(target);
    DWORD last_error = ERROR_ACCESS_DENIED;
    constexpr int kBackoffMs[6] = {10, 20, 40, 80, 160, 320};
    for (int attempt = 0; attempt < 8; ++attempt) {
        // Unpredictable sibling temp name; CREATE_NEW + OPEN_REPARSE_POINT
        // refuses to follow a pre-planted symlink/reparse point.
        const std::string hex = crypto::random_hex8();
        std::wstring tmp_name =
            target.filename().wstring() + L".tmp." + std::to_wstring(pid) + L".";
        tmp_name.append(hex.begin(), hex.end());
        const std::filesystem::path tmp = path_for_io(target.parent_path() / tmp_name);

        HANDLE h = ::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS) {
                last_error = err;
                continue;  // name collision: retry with a fresh random suffix
            }
            ::SetLastError(err);
            return false;
        }
        const bool wrote = write_all(h, contents) && ::FlushFileBuffers(h) != 0;
        if (!wrote) {
            const DWORD err = ::GetLastError();
            ::CloseHandle(h);
            ::DeleteFileW(tmp.c_str());
            ::SetLastError(err);
            return false;
        }
        ::CloseHandle(h);

        if (::MoveFileExW(tmp.c_str(), io_target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
            return true;
        }
        // Capture the rename error before cleanup so last_os_error_text()
        // reports the real code instead of whatever DeleteFileW sets.
        const DWORD move_err = ::GetLastError();
        ::DeleteFileW(tmp.c_str());
        last_error = move_err;
        if (!is_lock_error(move_err)) {
            ::SetLastError(move_err);
            return false;
        }
        // 10/20/40/80/160/320 ms backoff on OneDrive-style lock errors
        std::this_thread::sleep_for(
            std::chrono::milliseconds(kBackoffMs[attempt < 6 ? attempt : 5]));
    }
    ::SetLastError(last_error);
    return false;
}

std::optional<std::string> read_file_text(const std::filesystem::path& p, std::size_t max_bytes) {
    constexpr std::size_t kMaxSize = std::numeric_limits<std::size_t>::max();
    const std::size_t read_cap = max_bytes > kMaxSize - 3 ? kMaxSize : max_bytes + 3;
    auto bytes = read_file_bytes(p, read_cap);  // tolerate a UTF-8 BOM within the cap
    if (!bytes) return std::nullopt;
    std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    if (text.size() > max_bytes) return std::nullopt;
    return text;
}

std::optional<std::vector<std::uint8_t>> read_file_bytes(const std::filesystem::path& p,
                                                         std::size_t max_bytes) {
    HANDLE h = ::CreateFileW(path_for_io(p).c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;

    // Size comes from the opened handle (no path-level stat race).
    LARGE_INTEGER initial{};
    if (::GetFileSizeEx(h, &initial) == 0 || initial.QuadPart < 0 ||
        static_cast<std::uint64_t>(initial.QuadPart) > max_bytes) {
        ::CloseHandle(h);
        return std::nullopt;
    }

    std::vector<std::uint8_t> out(static_cast<std::size_t>(initial.QuadPart));
    std::size_t total = 0;
    while (total < out.size()) {
        DWORD got = 0;
        const DWORD want =
            static_cast<DWORD>(std::min<std::size_t>(out.size() - total, 1u << 30));
        if (::ReadFile(h, out.data() + total, want, &got, nullptr) == 0 || got == 0) {
            ::CloseHandle(h);
            return std::nullopt;  // shrank mid-read: caller retries
        }
        total += got;
    }
    // Consistency check: if the file grew while we read, the buffer would be a
    // silently truncated snapshot (data loss for refactor backups). Fail so
    // the caller retries / re-reads.
    std::uint8_t extra = 0;
    DWORD extra_got = 0;
    if (::ReadFile(h, &extra, 1, &extra_got, nullptr) != 0 && extra_got != 0) {
        ::CloseHandle(h);
        return std::nullopt;
    }
    LARGE_INTEGER final_size{};
    const bool size_known = ::GetFileSizeEx(h, &final_size) != 0;
    ::CloseHandle(h);
    if (size_known && final_size.QuadPart != initial.QuadPart) return std::nullopt;
    return out;
}

std::filesystem::path canonical_or_lexical(const std::filesystem::path& p) {
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(p, ec);
    if (!ec) return canon;
    return p.lexically_normal();
}

// ---------------------------------------------------------------------------
void* load_system_library(const char* ascii_name) {
    if (ascii_name == nullptr) return nullptr;
    const std::string_view name(ascii_name);
    // System32-only load: a path-qualified or drive-qualified name would let
    // the caller (or a poisoned config) escape LOAD_LIBRARY_SEARCH_SYSTEM32.
    if (name.empty() || name.find('\\') != std::string_view::npos ||
        name.find('/') != std::string_view::npos || name.find(':') != std::string_view::npos ||
        name.find("..") != std::string_view::npos) {
        return nullptr;
    }
    const std::wstring wide = utf8_to_utf16(ascii_name);
    return ::LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

std::optional<std::string> read_credential_exa_key() {
    PCREDENTIALW cred = nullptr;
    if (::CredReadW(L"VibeZoo:EXA_API_KEY", CRED_TYPE_GENERIC, 0, &cred) == 0) {
        return std::nullopt;
    }
    std::string out;
    if (cred->CredentialBlob != nullptr && cred->CredentialBlobSize > 0) {
        // cmdkey stores the password as UTF-16LE; CredWrite callers may store
        // raw bytes. Prefer UTF-16 when the blob looks like wide chars.
        const auto* bytes = reinterpret_cast<const char*>(cred->CredentialBlob);
        const DWORD size = cred->CredentialBlobSize;
        if (size % 2 == 0) {
            const auto* wide = reinterpret_cast<const wchar_t*>(cred->CredentialBlob);
            const int wide_len = static_cast<int>(size / sizeof(wchar_t));
            bool looks_utf16 = wide_len > 0;
            for (int i = 0; i < wide_len && looks_utf16; ++i) {
                if (wide[i] > 0x7F) looks_utf16 = false;
            }
            if (looks_utf16) {
                const int n = WideCharToMultiByte(CP_UTF8, 0, wide, wide_len, nullptr, 0, nullptr, nullptr);
                if (n > 0) {
                    out.resize(static_cast<std::size_t>(n));
                    WideCharToMultiByte(CP_UTF8, 0, wide, wide_len, out.data(), n, nullptr, nullptr);
                }
            }
        }
        if (out.empty()) {
            out.assign(bytes, size);
        }
    }
    ::CredFree(cred);
    if (out.empty()) return std::nullopt;
    return out;
}

bool move_to_recycle_bin(const std::filesystem::path& p) {
    if (p.empty()) return false;
    // SHFileOperationW rejects the \\?\ extended prefix. Undo it, normalize to
    // a plain absolute path with backslashes, and double-NUL terminate.
    std::wstring wide = p.native();
    std::replace(wide.begin(), wide.end(), L'/', L'\\');
    if (wide.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        wide = L"\\\\" + wide.substr(8);
    } else if (wide.rfind(L"\\\\?\\", 0) == 0 || wide.rfind(L"\\\\.\\", 0) == 0) {
        wide = wide.substr(4);
    }
    std::error_code ec;
    const std::filesystem::path abs =
        std::filesystem::absolute(std::filesystem::path(wide), ec);
    wide = (ec ? std::filesystem::path(wide) : abs).lexically_normal().native();

    std::wstring with_nul = wide;
    with_nul.push_back(L'\0');  // double-NUL terminated list

    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = with_nul.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    if (::SHFileOperationW(&op) != 0) return false;
    return op.fAnyOperationsAborted == FALSE;
}

// ---------------------------------------------------------------------------
namespace {

constexpr std::size_t kMaxCapturePngBytes = 16u * 1024u * 1024u;

struct PngWriteCtx {
    std::vector<std::uint8_t>* out = nullptr;
    std::size_t limit = kMaxCapturePngBytes;
    bool overflowed = false;
};

void png_write_cb(void* context, void* data, int size) {
    auto* ctx = static_cast<PngWriteCtx*>(context);
    if (ctx == nullptr || ctx->overflowed || size <= 0) return;
    const std::size_t add = static_cast<std::size_t>(size);
    if (add > ctx->limit || ctx->out->size() > ctx->limit - add) {
        ctx->overflowed = true;
        return;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    ctx->out->insert(ctx->out->end(), bytes, bytes + add);
}

}  // namespace

bool capture_screen_png(std::vector<std::uint8_t>& out_png) {
    out_png.clear();
    const int vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return false;

    // RAII guards keep GDI handles leak-free even when vector allocation throws.
    struct DcGuard {
        HDC h = nullptr;
        ~DcGuard() {
            if (h != nullptr) ::DeleteDC(h);
        }
    };
    struct BitmapGuard {
        HBITMAP h = nullptr;
        ~BitmapGuard() {
            if (h != nullptr) ::DeleteObject(h);
        }
    };

    DcGuard screen{::CreateDCW(L"DISPLAY", nullptr, nullptr, nullptr)};
    if (screen.h == nullptr) return false;
    DcGuard mem{::CreateCompatibleDC(screen.h)};
    BitmapGuard bmp{::CreateCompatibleBitmap(screen.h, vw, vh)};
    if (mem.h == nullptr || bmp.h == nullptr) return false;

    const HGDIOBJ old = ::SelectObject(mem.h, bmp.h);
    if (old == nullptr || old == HGDI_ERROR) return false;
    const BOOL blt = ::BitBlt(mem.h, 0, 0, vw, vh, screen.h, vx, vy, SRCCOPY | CAPTUREBLT);
    // GetDIBits requires the bitmap NOT to be selected into any DC.
    ::SelectObject(mem.h, old);
    if (blt == 0) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = vw;
    bmi.bmiHeader.biHeight = -vh;  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    const std::size_t pixel_count =
        static_cast<std::size_t>(vw) * static_cast<std::size_t>(vh);
    std::vector<std::uint8_t> bgra(pixel_count * 4u);
    if (::GetDIBits(screen.h, bmp.h, 0, static_cast<UINT>(vh), bgra.data(), &bmi,
                    DIB_RGB_COLORS) == 0) {
        return false;
    }
    // BGRA (DIB) -> 3-channel RGB (screen capture carries no alpha channel).
    std::vector<std::uint8_t> rgb(pixel_count * 3u);
    for (std::size_t p = 0; p < pixel_count; ++p) {
        rgb[p * 3u + 0u] = bgra[p * 4u + 2u];
        rgb[p * 3u + 1u] = bgra[p * 4u + 1u];
        rgb[p * 3u + 2u] = bgra[p * 4u + 0u];
    }
    bgra.clear();
    bgra.shrink_to_fit();

    PngWriteCtx ctx{&out_png, kMaxCapturePngBytes, false};
    const int ok = stbi_write_png_to_func(&png_write_cb, &ctx, vw, vh, 3, rgb.data(), vw * 3);
    if (ok == 0 || ctx.overflowed || out_png.size() > kMaxCapturePngBytes) {
        out_png.clear();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
FileLock::FileLock(const std::filesystem::path& lock_path, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    HANDLE h = INVALID_HANDLE_VALUE;
    while (true) {
        h = ::CreateFileW(path_for_io(lock_path).c_str(), GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        const DWORD err = ::GetLastError();
        if (err != ERROR_SHARING_VIOLATION || std::chrono::steady_clock::now() >= deadline) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    OVERLAPPED ov{};
    ov.Offset = 0;
    ov.OffsetHigh = 0;
    ov.hEvent = nullptr;
    constexpr DWORD kFlags = LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY;
    while (true) {
        if (::LockFileEx(h, kFlags, 0, 1, 0, &ov) != 0) {
            handle_ = h;
            acquired_ = true;
            return;
        }
        const DWORD err = ::GetLastError();
        if ((err != ERROR_LOCK_VIOLATION && err != ERROR_SHARING_VIOLATION) ||
            std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::CloseHandle(h);
}

FileLock::~FileLock() {
    if (handle_ == nullptr) return;
    HANDLE h = static_cast<HANDLE>(handle_);
    OVERLAPPED ov{};
    ::UnlockFileEx(h, 0, 1, 0, &ov);
    ::CloseHandle(h);
}

bool FileLock::acquired() const { return acquired_; }

}  // namespace vibezoo::platform
