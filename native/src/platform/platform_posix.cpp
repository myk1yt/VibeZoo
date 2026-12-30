#if !defined(_WIN32)

// VibeZoo native -- POSIX implementation of the platform OS boundary.
#include "platform.hpp"

#include "platform/crypto_hash.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <limits.h>
#include <stdlib.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <iconv.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <Security/Security.h>
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#endif

namespace vibezoo::platform {

namespace {

std::filesystem::path fallback_executable_dir() {
    std::error_code ec;
    const auto current = std::filesystem::current_path(ec);
    if (ec) return {};
    const auto canonical = std::filesystem::weakly_canonical(current, ec);
    return ec ? current : canonical;
}

struct Utf8Lead {
    unsigned char first_min;
    unsigned char first_max;
    std::size_t length;
    char32_t minimum;
};

constexpr std::array<Utf8Lead, 4> kUtf8Leads{{
    {0x00, 0x7F, 1, 0x00000},
    {0xC2, 0xDF, 2, 0x00080},
    {0xE0, 0xEF, 3, 0x00800},
    {0xF0, 0xF4, 4, 0x10000},
}};

bool decode_utf8(std::string_view input, std::size_t& offset, char32_t& codepoint) {
    if (offset >= input.size()) return false;
    const auto lead = static_cast<unsigned char>(input[offset]);
    const Utf8Lead* spec = nullptr;
    for (const auto& candidate : kUtf8Leads) {
        if (lead >= candidate.first_min && lead <= candidate.first_max) {
            spec = &candidate;
            break;
        }
    }
    if (spec == nullptr || input.size() - offset < spec->length) return false;

    constexpr unsigned char kMasks[] = {0x00, 0x7F, 0x1F, 0x0F, 0x07};
    char32_t value = lead & kMasks[spec->length];
    for (std::size_t i = 1; i < spec->length; ++i) {
        const auto continuation = static_cast<unsigned char>(input[offset + i]);
        if ((continuation & 0xC0) != 0x80) return false;
        value = (value << 6) | (continuation & 0x3F);
    }
    if (value < spec->minimum || value > 0x10FFFF ||
        (value >= 0xD800 && value <= 0xDFFF)) {
        return false;
    }
    codepoint = value;
    offset += spec->length;
    return true;
}

struct Utf8Encode {
    char32_t maximum;
    unsigned char mask;
    unsigned char marker;
    std::size_t length;
};

constexpr std::array<Utf8Encode, 4> kUtf8Encodes{{
    {0x0007F, 0x7F, 0x00, 1},
    {0x0007FF, 0x1F, 0xC0, 2},
    {0x00FFFF, 0x0F, 0xE0, 3},
    {0x10FFFF, 0x07, 0xF0, 4},
}};

bool append_utf8(std::string& output, char32_t codepoint) {
    const Utf8Encode* spec = nullptr;
    for (const auto& candidate : kUtf8Encodes) {
        if (codepoint <= candidate.maximum) {
            spec = &candidate;
            break;
        }
    }
    if (spec == nullptr || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) return false;

    std::array<char, 4> bytes{};
    char32_t value = codepoint;
    for (std::size_t i = spec->length; i > 1; --i) {
        bytes[i - 1] = static_cast<char>((value & 0x3F) | 0x80);
        value >>= 6;
    }
    bytes[0] = static_cast<char>((value & spec->mask) | spec->marker);
    output.append(bytes.data(), spec->length);
    return true;
}

#if defined(__APPLE__) || defined(__linux__)

std::string strip_jsonc(std::string_view input) {
    std::string output;
    output.reserve(input.size());
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char c = input[i];
        if (in_string) {
            output.push_back(c);
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            output.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '/') {
            while (i < input.size() && input[i] != '\n') ++i;
            if (i < input.size()) output.push_back('\n');
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '*') {
            i += 2;
            while (i + 1 < input.size() && !(input[i] == '*' && input[i + 1] == '/')) ++i;
            if (i + 1 < input.size()) ++i;
            continue;
        }
        output.push_back(c);
    }
    return output;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_hex_quad(std::string_view input, std::size_t offset, char32_t& value) {
    if (offset > input.size() || input.size() - offset < 4) return false;
    value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const int digit = hex_digit(input[offset + i]);
        if (digit < 0) return false;
        value = (value << 4) | static_cast<char32_t>(digit);
    }
    return true;
}

bool parse_json_string(std::string_view input, std::size_t quote, std::string& output) {
    if (quote >= input.size() || input[quote] != '"') return false;
    output.clear();
    std::size_t i = quote + 1;
    while (i < input.size()) {
        const auto c = static_cast<unsigned char>(input[i++]);
        if (c == '"') return true;
        if (c < 0x20) return false;
        if (c != '\\') {
            output.push_back(static_cast<char>(c));
            continue;
        }
        if (i >= input.size()) return false;
        const char escaped = input[i++];
        switch (escaped) {
            case '"': output.push_back('"'); break;
            case '\\': output.push_back('\\'); break;
            case '/': output.push_back('/'); break;
            case 'b': output.push_back('\b'); break;
            case 'f': output.push_back('\f'); break;
            case 'n': output.push_back('\n'); break;
            case 'r': output.push_back('\r'); break;
            case 't': output.push_back('\t'); break;
            case 'u': {
                char32_t unit = 0;
                if (!parse_hex_quad(input, i, unit)) return false;
                i += 4;
                char32_t codepoint = unit;
                if (unit >= 0xD800 && unit <= 0xDBFF) {
                    if (input.size() - i < 6 || input[i] != '\\' || input[i + 1] != 'u') {
                        return false;
                    }
                    char32_t low = 0;
                    if (!parse_hex_quad(input, i + 2, low) || low < 0xDC00 || low > 0xDFFF) {
                        return false;
                    }
                    codepoint = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
                    i += 6;
                } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                    return false;
                }
                if (codepoint == 0 || !append_utf8(output, codepoint)) return false;
                break;
            }
            default: return false;
        }
    }
    return false;
}

std::optional<std::string> read_settings_custom_storage(const std::filesystem::path& user_dir) {
    const auto text = read_file_text(user_dir / "settings.json", 4 * 1024 * 1024);
    if (!text) return std::nullopt;
    const std::string stripped = strip_jsonc(*text);
    constexpr std::string_view kKey = "\"zoo-code.customStoragePath\"";
    const std::size_t key = stripped.find(kKey);
    if (key == std::string::npos) return std::nullopt;
    std::size_t i = key + kKey.size();
    while (i < stripped.size() &&
           (stripped[i] == ' ' || stripped[i] == '\t' || stripped[i] == '\r' || stripped[i] == '\n')) {
        ++i;
    }
    if (i >= stripped.size() || stripped[i++] != ':') return std::nullopt;
    while (i < stripped.size() &&
           (stripped[i] == ' ' || stripped[i] == '\t' || stripped[i] == '\r' || stripped[i] == '\n')) {
        ++i;
    }
    std::string value;
    if (!parse_json_string(stripped, i, value) || value.find('\0') != std::string::npos) {
        return std::nullopt;
    }
    return value;
}

#endif

#if defined(__APPLE__) || defined(__linux__)

bool path_slot_available(const std::filesystem::path& path) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (!ec && status.type() == std::filesystem::file_type::not_found) return true;
    return ec == std::errc::no_such_file_or_directory;
}

#endif

#if defined(__APPLE__)

struct CfGuard {
    CFTypeRef ref = nullptr;
    CfGuard() = default;
    explicit CfGuard(CFTypeRef r) : ref(r) {}
    CfGuard(const CfGuard&) = delete;
    CfGuard& operator=(const CfGuard&) = delete;
    ~CfGuard() {
        if (ref != nullptr) ::CFRelease(ref);
    }
};

struct CgImageGuard {
    CGImageRef image = nullptr;
    CgImageGuard() = default;
    explicit CgImageGuard(CGImageRef i) : image(i) {}
    CgImageGuard(const CgImageGuard&) = delete;
    CgImageGuard& operator=(const CgImageGuard&) = delete;
    ~CgImageGuard() {
        if (image != nullptr) ::CGImageRelease(image);
    }
};

#endif

#if defined(__linux__)
constexpr std::size_t kMaxCapturePngBytes = 16u * 1024u * 1024u;
#endif

#if defined(__linux__)

bool write_all_fd(int fd, std::string_view contents) {
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const ssize_t written = ::write(fd, contents.data() + offset, contents.size() - offset);
        if (written > 0) {
            offset += static_cast<std::size_t>(written);
        } else if (written < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool write_new_text_file(const std::filesystem::path& path, std::string_view contents) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    bool ok = write_all_fd(fd, contents);
    if (::close(fd) != 0) ok = false;
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    return ok;
}

struct CaptureFileGuard {
    std::filesystem::path path;
    ~CaptureFileGuard() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

bool run_capture_cmd(const std::vector<std::string>& args, std::vector<std::uint8_t>* output) {
    if (args.empty()) return false;
    if (output != nullptr) output->clear();

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args) argv.push_back(const_cast<char*>(arg.data()));
    argv.push_back(nullptr);

    int pipe_fds[2];
    if (::pipe(pipe_fds) != 0) return false;
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        return false;
    }
    if (pid == 0) {
        ::close(pipe_fds[0]);
        if (::dup2(pipe_fds[1], STDOUT_FILENO) < 0) ::_exit(127);
        if (pipe_fds[1] != STDOUT_FILENO) ::close(pipe_fds[1]);
        const int null_fd = ::open("/dev/null", O_RDWR);
        if (null_fd < 0) ::_exit(127);
        if (::dup2(null_fd, STDIN_FILENO) < 0) ::_exit(127);
        if (::dup2(null_fd, STDERR_FILENO) < 0) ::_exit(127);
        if (null_fd != STDIN_FILENO && null_fd != STDERR_FILENO) ::close(null_fd);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    ::close(pipe_fds[1]);
    int read_fd = pipe_fds[0];
    bool child_done = false;
    bool ok = true;
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);

    const auto close_read = [&]() {
        if (read_fd >= 0) {
            ::close(read_fd);
            read_fd = -1;
        }
    };
    const auto stop_child = [&]() {
        if (child_done) return;
        ::kill(pid, SIGKILL);
        while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
        }
        child_done = true;
    };

    std::array<char, 8192> buffer{};
    while (read_fd >= 0 || !child_done) {
        if (std::chrono::steady_clock::now() >= deadline) {
            ok = false;
            break;
        }
        if (read_fd >= 0) {
            pollfd descriptor{read_fd, POLLIN, 0};
            int wait_ms = 50;
            const auto remaining = deadline - std::chrono::steady_clock::now();
            if (remaining <= std::chrono::milliseconds(0)) {
                wait_ms = 0;
            } else {
                const auto remaining_ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(remaining);
                if (remaining_ms < std::chrono::milliseconds(50)) {
                    wait_ms = static_cast<int>(remaining_ms.count() + 1);
                }
            }
            const int polled = ::poll(&descriptor, 1, wait_ms);
            if (polled > 0) {
                if ((descriptor.revents & POLLNVAL) != 0) {
                    ok = false;
                } else {
                    const ssize_t count = ::read(read_fd, buffer.data(), buffer.size());
                    if (count > 0) {
                        if (output != nullptr) {
                            const auto amount = static_cast<std::size_t>(count);
                            if (amount > kMaxCapturePngBytes - output->size()) {
                                ok = false;
                            } else {
                                const auto* bytes =
                                    reinterpret_cast<const std::uint8_t*>(buffer.data());
                                try {
                                    output->insert(output->end(), bytes, bytes + amount);
                                } catch (...) {
                                    ok = false;
                                }
                            }
                        }
                    } else if (count == 0) {
                        close_read();
                    } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                        ok = false;
                    }
                }
            } else if (polled < 0 && errno != EINTR) {
                ok = false;
            }
        }
        if (!child_done) {
            const pid_t waited = ::waitpid(pid, &status, WNOHANG);
            if (waited == pid) {
                child_done = true;
            } else if (waited < 0 && errno != EINTR) {
                ok = false;
                child_done = true;
            }
        }
        if (!ok) break;
    }

    close_read();
    if (!ok) stop_child();
    if (ok && child_done && (WIFEXITED(status) == 0 || WEXITSTATUS(status) != 0)) ok = false;
    if (ok && output != nullptr && output->empty()) ok = false;
    if (!ok && output != nullptr) output->clear();
    return ok;
}

std::string url_encode_trash_path(const std::filesystem::path& path) {
    constexpr char kHex[] = "0123456789ABCDEF";
    const std::string input = path.string();
    std::string output;
    output.reserve(input.size());
    for (const unsigned char c : input) {
        const bool unreserved = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
                                c == '~' || c == '/';
        if (unreserved) {
            output.push_back(static_cast<char>(c));
        } else {
            output.push_back('%');
            output.push_back(kHex[c >> 4]);
            output.push_back(kHex[c & 0x0F]);
        }
    }
    return output;
}

#endif

// ---------------------------------------------------------------------------
// FIX-053: Windows codepage -> UTF-8 via iconv. Codepage numbers follow the
// Windows enumeration; the try-lists fall back to the closest iconv module.
// ---------------------------------------------------------------------------

struct IconvNameList {
    const char* const* names = nullptr;
    std::size_t count = 0;
};

IconvNameList iconv_names_for_codepage(unsigned codepage) {
    static constexpr std::array<const char*, 3> kCp949{"CP949", "UHC", "EUC-KR"};
    static constexpr std::array<const char*, 3> kCp932{"CP932", "SJIS", "SHIFT_JIS"};
    static constexpr std::array<const char*, 1> kCp51932{"EUC-JP"};
    static constexpr std::array<const char*, 3> kCp936{"GBK", "CP936", "EUC-CN"};
    static constexpr std::array<const char*, 1> kCp54936{"GB18030"};
    static constexpr std::array<const char*, 2> kCp950{"CP950", "BIG5"};
    static constexpr std::array<const char*, 2> kCp1252{"CP1252", "ISO-8859-1"};
    switch (codepage) {
        case 949: return {kCp949.data(), kCp949.size()};
        case 932: return {kCp932.data(), kCp932.size()};
        case 51932: return {kCp51932.data(), kCp51932.size()};
        case 936: return {kCp936.data(), kCp936.size()};
        case 54936: return {kCp54936.data(), kCp54936.size()};
        case 950: return {kCp950.data(), kCp950.size()};
        case 1252: return {kCp1252.data(), kCp1252.size()};
        default: return {};
    }
}

// glibc and Apple code the input buffer as char**; GNU libiconv built as a
// package codes it as const char**. Pick whichever prototype <iconv.h> has.
template <typename IconvFn>
std::size_t iconv_run(IconvFn fn, iconv_t cd, char** in_buf, std::size_t* in_left,
                      char** out_buf, std::size_t* out_left) {
    if constexpr (std::is_invocable_r_v<std::size_t, IconvFn, iconv_t, const char**, std::size_t*,
                                        char**, std::size_t*>) {
        return fn(cd, const_cast<const char**>(in_buf), in_left, out_buf, out_left);
    } else {
        return fn(cd, in_buf, in_left, out_buf, out_left);
    }
}

// glibc, musl and macOS all define iconv_t as a pointer type, so -1 has to be
// produced with reinterpret_cast (static_cast rejects integral-to-pointer).
iconv_t invalid_iconv() {
    return reinterpret_cast<iconv_t>(static_cast<std::intptr_t>(-1));
}

}  // namespace

// ---------------------------------------------------------------------------
void prepare_standard_streams() {
}

bool is_debug() {
    const char* v = std::getenv("VIBEZOO_DEBUG");
    return v != nullptr && std::string_view(v) == "1";
}

// ---------------------------------------------------------------------------
std::wstring utf8_to_utf16(std::string_view utf8) {
    try {
        std::wstring output;
        output.reserve(utf8.size());
        std::size_t offset = 0;
        while (offset < utf8.size()) {
            char32_t codepoint = 0;
            if (!decode_utf8(utf8, offset, codepoint)) return {};
            output.push_back(static_cast<wchar_t>(codepoint));
        }
        return output;
    } catch (...) {
        return {};
    }
}

std::string utf16_to_utf8(std::wstring_view utf16) {
    try {
        std::string output;
        output.reserve(utf16.size());
        for (const wchar_t unit : utf16) {
            const auto codepoint = static_cast<std::make_unsigned_t<wchar_t>>(unit);
            if (codepoint > 0x10FFFF || !append_utf8(output, static_cast<char32_t>(codepoint))) {
                return {};
            }
        }
        return output;
    } catch (...) {
        return {};
    }
}

bool legacy_codepage_to_utf8(unsigned codepage, std::string_view input, std::string& out) {
    out.clear();
    try {
        if (input.empty()) return true;
        const IconvNameList names = iconv_names_for_codepage(codepage);
        if (names.count == 0) return false;
        iconv_t cd = invalid_iconv();
        for (std::size_t i = 0; i < names.count; ++i) {
            cd = ::iconv_open("UTF-8", names.names[i]);
            if (cd != invalid_iconv()) break;
        }
        if (cd == invalid_iconv()) return false;
        struct IconvGuard {
            iconv_t handle;
            ~IconvGuard() { ::iconv_close(handle); }
        } guard{cd};

        if (input.size() > (std::numeric_limits<std::size_t>::max() - 16u) / 4u) return false;
        out.resize(input.size() * 4u + 16u);
        char* in_ptr = const_cast<char*>(input.data());
        std::size_t in_left = input.size();
        char* out_ptr = out.data();
        std::size_t out_left = out.size();
        for (;;) {
            const std::size_t rc = iconv_run(&::iconv, cd, &in_ptr, &in_left, &out_ptr, &out_left);
            if (rc != static_cast<std::size_t>(-1)) break;
            if (errno == E2BIG) {
                const std::size_t used = static_cast<std::size_t>(out_ptr - out.data());
                if (out.size() > (std::numeric_limits<std::size_t>::max() - 16u) / 2u) {
                    out.clear();
                    return false;
                }
                out.resize(out.size() * 2u);
                out_ptr = out.data() + used;
                out_left = out.size() - used;
                continue;
            }
            out.clear();
            return false;
        }
        (void)::iconv(cd, nullptr, nullptr, &out_ptr, &out_left);
        out.resize(static_cast<std::size_t>(out_ptr - out.data()));
        return true;
    } catch (...) {
        out.clear();
        return false;
    }
}

std::filesystem::path path_from_utf8(std::string_view utf8) {
    return std::filesystem::path(std::string(utf8));
}

std::string path_to_utf8(const std::filesystem::path& path) { return path.string(); }

std::filesystem::path path_for_io(const std::filesystem::path& path) { return path; }

std::string last_os_error_text() { return std::generic_category().message(errno); }

// ---------------------------------------------------------------------------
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
    if (const passwd* entry = ::getpwuid(::getuid());
        entry != nullptr && entry->pw_dir != nullptr && *entry->pw_dir != '\0') {
        return std::filesystem::path(entry->pw_dir);
    }
    return std::filesystem::current_path();
}

std::filesystem::path vibezoo_home() {
    if (const auto v = getenv_utf8("VIBEZOO_HOME"); v) return std::filesystem::path(*v);
    return home_dir() / ".vibezoo";
}

std::filesystem::path executable_dir() {
    try {
#if defined(__linux__)
        std::vector<char> buffer(PATH_MAX > 0 ? static_cast<std::size_t>(PATH_MAX) : 1024u);
        for (;;) {
            const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size());
            if (length < 0) return fallback_executable_dir();
            if (static_cast<std::size_t>(length) < buffer.size()) {
                const std::filesystem::path self(
                    std::string(buffer.data(), static_cast<std::size_t>(length)));
                std::error_code ec;
                const auto canonical = std::filesystem::weakly_canonical(self, ec);
                return ec ? fallback_executable_dir() : canonical.parent_path();
            }
            if (buffer.size() >= 1024u * 1024u) return fallback_executable_dir();
            buffer.resize(buffer.size() * 2);
        }
#elif defined(__APPLE__)
        // The size probe always returns -1 by design; only *size matters.
        std::uint32_t size = 0;
        (void)::_NSGetExecutablePath(nullptr, &size);
        if (size == 0) return fallback_executable_dir();
        std::vector<char> buffer(size);
        while (::_NSGetExecutablePath(buffer.data(), &size) != 0) {
            if (size <= buffer.size() || size > 1024u * 1024u) return fallback_executable_dir();
            buffer.resize(size);
        }
        char resolved[PATH_MAX];
        if (::realpath(buffer.data(), resolved) == nullptr) return fallback_executable_dir();
        std::error_code ec;
        const auto canonical = std::filesystem::weakly_canonical(resolved, ec);
        return ec ? fallback_executable_dir() : canonical.parent_path();
#else
        return fallback_executable_dir();
#endif
    } catch (...) {
        return fallback_executable_dir();
    }
}

std::vector<std::filesystem::path> vscode_user_dirs() {
#if defined(__APPLE__) || defined(__linux__)
    try {
        const auto home = home_dir();
        if (home.empty()) return {};
#if defined(__APPLE__)
        const std::vector<std::filesystem::path> user_dirs{
            home / "Library/Application Support/Code/User",
            home / "Library/Application Support/Code - Insiders/User",
        };
#else
        const std::vector<std::filesystem::path> user_dirs{
            home / ".config/Code/User",
            home / ".config/Code - Insiders/User",
        };
#endif
        constexpr std::string_view kZooSettingsRel =
            "globalStorage/zoocodeorganization.zoo-code/settings";
        std::vector<std::filesystem::path> result;
        for (const auto& user_dir : user_dirs) {
            std::error_code ec;
            if (!std::filesystem::is_directory(user_dir, ec) || ec) continue;
            std::filesystem::path settings_dir =
                user_dir / std::filesystem::path(kZooSettingsRel);
            if (const auto custom = read_settings_custom_storage(user_dir);
                custom && !custom->empty()) {
                const std::filesystem::path custom_path(*custom);
                if (custom_path.is_absolute()) settings_dir = custom_path / "settings";
            }
            result.push_back(settings_dir);
        }
        return result;
    } catch (...) {
        return {};
    }
#else
    return {};
#endif
}

bool is_cmd_safe_path(const std::filesystem::path& p) {
    const std::string s = path_to_utf8(p);
    if (s.find_first_of(" \t") != std::string::npos) return false;
    return s.find_first_of("&|^%()<>!;,=\"") == std::string::npos;
}

std::optional<std::wstring> short_path_name(const std::filesystem::path&) { return std::nullopt; }

// ---------------------------------------------------------------------------
bool atomic_write_text(const std::filesystem::path& target, std::string_view contents) {
    std::filesystem::path tmp;
    bool temp_owned = false;
    try {
        std::error_code ec;
        const auto parent = target.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) return false;
        }
        tmp = parent / (target.filename().string() + ".tmp." + crypto::random_hex8());
        bool wrote = false;
        {
            std::ofstream output(tmp, std::ios::binary | std::ios::trunc);
            if (!output) return false;
            temp_owned = true;
            output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
            wrote = static_cast<bool>(output);
            output.flush();
            wrote = wrote && static_cast<bool>(output);
            output.close();
            wrote = wrote && static_cast<bool>(output);
        }
        if (!wrote) {
            std::filesystem::remove(tmp, ec);
            temp_owned = false;
            return false;
        }
        std::filesystem::rename(tmp, target, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            temp_owned = false;
            return false;
        }
        temp_owned = false;
        return true;
    } catch (...) {
        if (temp_owned) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
        }
        return false;
    }
}

std::optional<std::string> read_file_text(const std::filesystem::path& p, std::size_t max_bytes) {
    constexpr std::size_t kMaxSize = std::numeric_limits<std::size_t>::max();
    const std::size_t read_cap = max_bytes > kMaxSize - 3 ? kMaxSize : max_bytes + 3;
    auto bytes = read_file_bytes(p, read_cap);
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

// ---------------------------------------------------------------------------
void* load_system_library(const char* ascii_name) {
    if (ascii_name == nullptr) return nullptr;
    const std::string_view name(ascii_name);
    if (name.empty() || name.find('\\') != std::string_view::npos ||
        name.find('/') != std::string_view::npos || name.find(':') != std::string_view::npos ||
        name.find("..") != std::string_view::npos) {
        return nullptr;
    }
    return ::dlopen(name.data(), RTLD_NOW | RTLD_LOCAL);
}

std::optional<std::string> read_credential_exa_key() {
    try {
#if defined(__APPLE__)
        CFMutableDictionaryRef query = ::CFDictionaryCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CfGuard query_guard{query};
        if (query == nullptr) return std::nullopt;
        ::CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
        ::CFDictionarySetValue(query, kSecAttrService, CFSTR("VibeZoo"));
        ::CFDictionarySetValue(query, kSecAttrAccount, CFSTR("EXA_API_KEY"));
        ::CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
        CFTypeRef item = nullptr;
        const OSStatus status = ::SecItemCopyMatching(query, &item);
        CfGuard item_guard{item};
        if (status != errSecSuccess || item == nullptr ||
            ::CFGetTypeID(item) != ::CFDataGetTypeID()) {
            return std::nullopt;
        }
        const auto data = reinterpret_cast<CFDataRef>(item);
        const CFIndex length = ::CFDataGetLength(data);
        if (length <= 0) return std::nullopt;
        const UInt8* bytes = ::CFDataGetBytePtr(data);
        if (bytes == nullptr) return std::nullopt;
        return std::string(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(length));
#elif defined(__linux__)
        constexpr std::size_t kMaxBytes = 4u * 1024u;
        const auto key_path = vibezoo_home() / "credentials" / "EXA_API_KEY";
        int fd = -1;
        do {
            fd = ::open(key_path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        } while (fd < 0 && errno == EINTR);
        if (fd < 0) return std::nullopt;
        struct FdGuard {
            int fd;
            ~FdGuard() {
                if (fd >= 0) ::close(fd);
            }
        } guard{fd};

        struct stat status {};
        if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) ||
            (status.st_mode & (S_IRWXG | S_IRWXO)) != 0 || status.st_size < 0 ||
            static_cast<std::uintmax_t>(status.st_size) > kMaxBytes) {
            return std::nullopt;
        }

        std::vector<char> bytes(kMaxBytes + 1);
        std::size_t total = 0;
        while (total < bytes.size()) {
            const ssize_t count = ::read(fd, bytes.data() + total, bytes.size() - total);
            if (count > 0) {
                total += static_cast<std::size_t>(count);
            } else if (count == 0) {
                break;
            } else if (errno != EINTR) {
                return std::nullopt;
            }
        }
        if (total == 0 || total > kMaxBytes) return std::nullopt;
        return std::string(bytes.data(), total);
#else
        return std::nullopt;
#endif
    } catch (...) {
        return std::nullopt;
    }
}

bool move_to_recycle_bin(const std::filesystem::path& p) {
    if (p.empty()) return false;
    try {
        const auto name = p.filename();
        if (name.empty() || name == "." || name == "..") return false;
        const auto home = home_dir();
        if (home.empty()) return false;
#if defined(__APPLE__)
        const auto trash = home / ".Trash";
        std::error_code ec;
        std::filesystem::create_directories(trash, ec);
        if (ec) return false;
        std::filesystem::path destination;
        for (std::size_t suffix = 0;; ++suffix) {
            const std::string filename =
                name.string() + (suffix == 0 ? std::string() : "." + std::to_string(suffix));
            destination = trash / filename;
            if (path_slot_available(destination)) break;
            if (suffix >= 1000000) return false;
        }
        std::filesystem::rename(p, destination, ec);
        return !ec;
#elif defined(__linux__)
        const auto trash = home / ".local/share/Trash";
        const auto files = trash / "files";
        const auto info = trash / "info";
        std::error_code ec;
        std::filesystem::create_directories(files, ec);
        if (ec) return false;
        std::filesystem::create_directories(info, ec);
        if (ec) return false;

        const auto absolute = std::filesystem::absolute(p, ec);
        if (ec) return false;
        const auto encoded_path = url_encode_trash_path(absolute.lexically_normal());
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        if (::localtime_r(&now, &local) == nullptr) return false;
        char deletion_date[32]{};
        if (std::strftime(deletion_date, sizeof(deletion_date), "%Y-%m-%dT%H:%M:%S", &local) == 0) {
            return false;
        }

        std::filesystem::path destination;
        std::filesystem::path info_path;
        for (std::size_t suffix = 0;; ++suffix) {
            const std::string filename =
                name.string() + (suffix == 0 ? std::string() : "." + std::to_string(suffix));
            destination = files / filename;
            info_path = info / (filename + ".trashinfo");
            if (path_slot_available(destination) && path_slot_available(info_path)) break;
            if (suffix >= 1000000) return false;
        }
        const std::string contents = "[Trash Info]\nPath=" + encoded_path +
                                     "\nDeletionDate=" + deletion_date + "\n";
        if (!write_new_text_file(info_path, contents)) return false;
        struct InfoGuard {
            const std::filesystem::path& path;
            bool committed = false;
            ~InfoGuard() {
                if (!committed) {
                    std::error_code cleanup_ec;
                    std::filesystem::remove(path, cleanup_ec);
                }
            }
        } info_guard{info_path};
        std::filesystem::rename(p, destination, ec);
        if (ec) return false;
        info_guard.committed = true;
        return true;
#else
        return false;
#endif
    } catch (...) {
        return false;
    }
}

// ---------------------------------------------------------------------------
bool capture_screen_png(std::vector<std::uint8_t>& out_png) {
    out_png.clear();
    try {
#if defined(__APPLE__)
        // CGDisplayCreateImage is obsoleted on macOS 15; a ScreenCaptureKit
        // backend is planned for a later release. Report unsupported.
        return false;
#elif defined(__linux__)
        if (run_capture_cmd({"grim", "-"}, &out_png)) return true;
        out_png.clear();
        const auto capture_path =
            std::filesystem::path("/tmp") / ("vibezoo-cap-" + crypto::random_hex8() + ".png");
        CaptureFileGuard capture_guard{capture_path};
        const bool ran = run_capture_cmd({"scrot", capture_path.string()}, nullptr);
        const auto bytes = ran ? read_file_bytes(capture_path, kMaxCapturePngBytes)
                               : std::nullopt;
        if (!bytes || bytes->empty()) return false;
        out_png = std::move(*bytes);
        return true;
#else
        return false;
#endif
    } catch (...) {
        out_png.clear();
        return false;
    }
}

// ---------------------------------------------------------------------------
FileLock::FileLock(const std::filesystem::path& lock_path, int timeout_ms) {
    int fd = -1;
    do {
        fd = ::open(lock_path.c_str(), O_CREAT | O_RDWR, 0666);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return;

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
            handle_ = reinterpret_cast<void*>(static_cast<std::uintptr_t>(fd) + 1u);
            acquired_ = true;
            return;
        }
        const int error = errno;
        if ((error != EWOULDBLOCK && error != EAGAIN && error != EINTR) ||
            std::chrono::steady_clock::now() >= deadline) {
            break;
        }
        const auto remaining = deadline - std::chrono::steady_clock::now();
        const auto delay =
            remaining < std::chrono::milliseconds(10) ? remaining : std::chrono::milliseconds(10);
        if (delay > std::chrono::milliseconds(0)) std::this_thread::sleep_for(delay);
    }
    ::close(fd);
}

FileLock::~FileLock() {
    if (handle_ == nullptr) return;
    const auto encoded = reinterpret_cast<std::uintptr_t>(handle_);
    const int fd = static_cast<int>(encoded - 1u);
    ::flock(fd, LOCK_UN);
    ::close(fd);
}

bool FileLock::acquired() const { return acquired_; }

}  // namespace vibezoo::platform

#endif  // !defined(_WIN32)
