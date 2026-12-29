// VibeZoo native -- Windows registry USER PATH registration
// (HKCU\Environment\Path; never the machine PATH, never admin, never setx).
// Non-fatal: failures are reported with the Win32 error code and the
// install/uninstall flow continues.
#include "install/path_env.hpp"

#include <optional>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

#include "install/installer.hpp"
#include "install/path_ops.hpp"
#include "platform/platform.hpp"

namespace vibezoo::install {

#ifdef _WIN32

namespace {

struct RegPathValue {
    DWORD error = ERROR_SUCCESS;
    bool missing = false;
    DWORD type = REG_EXPAND_SZ;
    std::string value;
};

RegPathValue read_environment_path(HKEY key) {
    RegPathValue out;
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = ::RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size);
    if (rc == ERROR_FILE_NOT_FOUND) {
        out.missing = true;
        out.type = REG_EXPAND_SZ;
        return out;
    }
    if (rc != ERROR_SUCCESS) {
        out.error = static_cast<DWORD>(rc);
        return out;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) {
        out.error = ERROR_INVALID_DATA;
        return out;
    }
    out.type = type;
    if (size == 0) return out;
    if (size % sizeof(wchar_t) != 0) {
        out.error = ERROR_INVALID_DATA;
        return out;
    }
    // FIX-064: the value can grow between the size query and the read (another
    // process expanding HKCU\Environment\Path); reallocate and retry up to 4x.
    std::wstring buffer;
    DWORD read_size = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
        buffer.assign(static_cast<std::size_t>(size) / sizeof(wchar_t), L'\0');
        read_size = size;
        rc = ::RegQueryValueExW(key, L"Path", nullptr, &type,
                                reinterpret_cast<LPBYTE>(buffer.data()), &read_size);
        if (rc == ERROR_MORE_DATA) {
            if (read_size < size) {
                DWORD requery = 0;
                const LONG qrc = ::RegQueryValueExW(key, L"Path", nullptr, nullptr, nullptr, &requery);
                if (qrc == ERROR_SUCCESS && requery > read_size) read_size = requery;
            }
            if (read_size % sizeof(wchar_t) != 0) {
                out.error = ERROR_INVALID_DATA;
                return out;
            }
            size = read_size;
            continue;
        }
        break;
    }
    if (rc != ERROR_SUCCESS) {
        out.error = static_cast<DWORD>(rc);
        return out;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) {
        out.error = ERROR_INVALID_DATA;
        return out;
    }
    std::size_t chars = static_cast<std::size_t>(read_size) / sizeof(wchar_t);
    if (chars > buffer.size()) chars = buffer.size();
    while (chars > 0 && buffer[chars - 1] == L'\0') --chars;
    const std::size_t nul = buffer.find(L'\0');
    if (nul != std::wstring::npos && nul < chars) chars = nul;
    out.value = platform::utf16_to_utf8(std::wstring_view(buffer.data(), chars));
    return out;
}

DWORD write_environment_path(HKEY key, DWORD type, const std::string& value) {
    const std::wstring wide = platform::utf8_to_utf16(value);
    const DWORD bytes = static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t));
    const LONG rc = ::RegSetValueExW(key, L"Path", 0, type,
                                     reinterpret_cast<const BYTE*>(wide.c_str()), bytes);
    return rc == ERROR_SUCCESS ? ERROR_SUCCESS : static_cast<DWORD>(rc);
}

// Best-effort: tell already-running shells/Explorer the environment changed.
// Failure is non-fatal (new logon sessions still read the registry).
void broadcast_environment_change() {
    DWORD_PTR ignored = 0;
    ::SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                          reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 5000,
                          &ignored);
}

}  // namespace

#endif  // _WIN32

PathEntryOutcome update_user_path(bool add) {
    PathEntryOutcome out;
#ifdef _WIN32
    HKEY key = nullptr;
    const LONG open_rc = ::RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0,
                                         KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (open_rc != ERROR_SUCCESS) {
        out.status = "error";
        out.error = "RegOpenKeyExW(HKCU\\Environment): " +
                    win32_error_text(static_cast<unsigned long>(open_rc));
        return out;
    }
    const RegPathValue current = read_environment_path(key);
    if (current.error != ERROR_SUCCESS) {
        ::RegCloseKey(key);
        out.status = "error";
        out.error = "RegQueryValueExW(Path): " +
                    win32_error_text(static_cast<unsigned long>(current.error));
        return out;
    }
    // Windows expands REG_EXPAND_SZ but not REG_SZ: preserve the value's type
    // and write the form that actually resolves for that type. A missing
    // value is created as REG_EXPAND_SZ with the %USERPROFILE% form.
    const std::string entry = (current.type == REG_SZ && !current.missing)
                                  ? path_to_utf8(canonical_user_bin_dir())
                                  : std::string(kUserPathEntry);
    std::optional<std::string> updated;
    const char* action_status = nullptr;
    if (add) {
        updated = path_add_entry(current.value, entry);
        action_status = "added";
    } else {
        if (current.missing) {
            ::RegCloseKey(key);
            out.status = "absent";
            return out;
        }
        updated = path_remove_entry(current.value, entry);
        action_status = "removed";
    }
    if (!updated) {
        ::RegCloseKey(key);
        out.status = add ? "exists" : "absent";
        return out;
    }
    const DWORD write_error = write_environment_path(key, current.type, *updated);
    ::RegCloseKey(key);
    if (write_error != ERROR_SUCCESS) {
        out.status = "error";
        out.error = "RegSetValueExW(Path): " +
                    win32_error_text(static_cast<unsigned long>(write_error));
        return out;
    }
    broadcast_environment_change();
    out.status = action_status;
    return out;
#else
    (void)add;
    out.status = "skipped";
    return out;
#endif
}

}  // namespace vibezoo::install
