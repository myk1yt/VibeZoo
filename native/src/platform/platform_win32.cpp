// VibeZoo native -- Win32 implementation of the platform OS boundary.
#include "platform.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <thread>

#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#include <wincred.h>

#include "nlohmann/json.hpp"

#pragma warning(push)
#pragma warning(disable : 4668)  // stb headers probe undefined macros
#include "stb/stb_image_write.h"
#pragma warning(pop)

namespace vibezoo::platform {

namespace {

// process-wide monotonic temp-file sequence for atomic_write_text
std::atomic<std::uint32_t> g_temp_seq{0};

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

std::optional<std::string> read_settings_custom_storage(const std::filesystem::path& user_dir) {
    const auto settings_path = user_dir / L"settings.json";
    const auto text = read_file_text(settings_path, 4 * 1024 * 1024);
    if (!text) return std::nullopt;
    std::string stripped = strip_jsonc(*text);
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

std::string path_to_utf8(const std::filesystem::path& path) {
    return utf16_to_utf8(path.native());
}

std::filesystem::path path_for_io(const std::filesystem::path& path) {
    if (path.empty() || path.native().size() <= 240 || path.is_relative()) return path;
    std::wstring wide = path.native();
    if (wide.rfind(L"\\\\?\\", 0) == 0 || wide.rfind(L"\\\\.\\", 0) == 0) return path;
    std::wstring absolute = std::filesystem::absolute(path).native();
    if (absolute.rfind(L"\\\\?\\", 0) == 0) return std::filesystem::path(absolute);
    absolute = L"\\\\?\\" + absolute;
    return std::filesystem::path(absolute);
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
    if (const auto v = getenv_utf8("VIBEZOO_HOME"); v) {
        return path_from_utf8(*v);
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
    const std::string s = p.generic_string();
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
bool atomic_write_text(const std::filesystem::path& target, std::string_view contents) {
    std::error_code ec;
    const auto parent = target.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(path_for_io(parent), ec);

    const auto pid = ::GetCurrentProcessId();
    for (int attempt = 0; attempt < 6; ++attempt) {
        const auto seq = static_cast<unsigned long>(g_temp_seq.fetch_add(1) + 1);
        const auto tmp = path_for_io(target.parent_path() /
                         (target.filename().wstring() + L".tmp." + std::to_wstring(pid) + L"." +
                          std::to_wstring(seq)));

        // write temp file
        {
            std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                std::error_code del_ec;
                std::filesystem::remove(tmp, del_ec);
                return false;
            }
            ofs.write(contents.data(), static_cast<std::streamsize>(contents.size()));
            ofs.flush();
            if (!ofs) {
                ofs.close();
                std::error_code del_ec;
                std::filesystem::remove(tmp, del_ec);
                return false;
            }
        }
        // flush to disk best-effort
        if (HANDLE h = ::CreateFileW(path_for_io(tmp).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
            h != INVALID_HANDLE_VALUE) {
            ::FlushFileBuffers(h);
            ::CloseHandle(h);
        }

        if (::MoveFileExW(path_for_io(tmp).c_str(), path_for_io(target).c_str(),
                          MOVEFILE_REPLACE_EXISTING) != 0) {
            return true;
        }
        const DWORD err = ::GetLastError();
        std::error_code del_ec;
        std::filesystem::remove(tmp, del_ec);
        if (!is_lock_error(err)) return false;
        // 10/20/40/80/160/320 ms backoff on OneDrive-style lock errors
        constexpr int kBackoffMs[6] = {10, 20, 40, 80, 160, 320};
        std::this_thread::sleep_for(std::chrono::milliseconds(kBackoffMs[attempt]));
    }
    return false;
}

std::optional<std::string> read_file_text(const std::filesystem::path& p, std::size_t max_bytes) {
    auto bytes = read_file_bytes(p, max_bytes + 3);  // tolerate a UTF-8 BOM within the cap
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
    HANDLE h = ::CreateFileW(path_for_io(p).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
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
    const std::wstring wide = widen(path_for_io(p));
    std::wstring with_nul = wide;
    with_nul.push_back(L'\0');  // double-NUL terminated list

    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = with_nul.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    return ::SHFileOperationW(&op) == 0;
}

// ---------------------------------------------------------------------------
namespace {

void png_write_cb(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<std::uint8_t>*>(context);
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    out->insert(out->end(), bytes, bytes + size);
}

}  // namespace

bool capture_screen_png(std::vector<std::uint8_t>& out_png) {
    out_png.clear();
    const int vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return false;

    HDC screen_dc = ::CreateDCW(L"DISPLAY", nullptr, nullptr, nullptr);
    if (screen_dc == nullptr) return false;

    bool ok = false;
    HDC mem_dc = ::CreateCompatibleDC(screen_dc);
    HBITMAP bmp = ::CreateCompatibleBitmap(screen_dc, vw, vh);
    if (mem_dc != nullptr && bmp != nullptr) {
        const HGDIOBJ old = ::SelectObject(mem_dc, bmp);
        if (::BitBlt(mem_dc, 0, 0, vw, vh, screen_dc, vx, vy, SRCCOPY) != 0) {
            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = vw;
            bmi.bmiHeader.biHeight = -vh;  // top-down
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;

            std::vector<std::uint8_t> rgba(static_cast<std::size_t>(vw) *
                                           static_cast<std::size_t>(vh) * 4u);
            if (::GetDIBits(screen_dc, bmp, 0, static_cast<UINT>(vh), rgba.data(), &bmi,
                            DIB_RGB_COLORS) != 0) {
                // BGRA (DIB) -> RGBA (stb)
                for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
                    std::swap(rgba[i], rgba[i + 2]);
                }
                ok = stbi_write_png_to_func(&png_write_cb, &out_png, vw, vh, 4, rgba.data(),
                                            vw * 4) != 0;
            }
        }
        ::SelectObject(mem_dc, old);
    }
    if (bmp != nullptr) ::DeleteObject(bmp);
    if (mem_dc != nullptr) ::DeleteDC(mem_dc);
    ::DeleteDC(screen_dc);
    return ok;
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
