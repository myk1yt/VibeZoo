// VibeZoo native_tests -- harness implementation.
#include "harness.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <thread>

#include "platform/platform.hpp"
#include "miniz.h"

#ifndef VIBEZOO_EXE_PATH
#error "VIBEZOO_EXE_PATH must be defined by the build (path to vibezoo.exe)"
#endif

namespace vztest {
namespace {

std::mutex g_check_mutex;
int g_checks = 0;
int g_failures = 0;
std::vector<std::string> g_failure_msgs;
const std::chrono::steady_clock::time_point g_start = std::chrono::steady_clock::now();

std::wstring to_wide(const std::filesystem::path& p) { return p.wstring(); }

std::wstring build_env_block(const EnvOverrides& overrides) {
    std::wstring block;
    LPWCH raw = GetEnvironmentStringsW();
    if (raw != nullptr) {
        for (const wchar_t* entry = raw; *entry != L'\0';) {
            const std::wstring item(entry);
            entry += item.size() + 1;
            const std::size_t eq = item.find(L'=');
            const std::wstring key = eq == std::wstring::npos ? item : item.substr(0, eq);
            bool overridden = false;
            for (const auto& [ok, ov] : overrides) {
                if (_wcsicmp(key.c_str(), ok.c_str()) == 0) {
                    overridden = true;
                    break;
                }
            }
            if (!overridden) block.append(item).push_back(L'\0');
        }
        FreeEnvironmentStringsW(raw);
    }
    for (const auto& [key, value] : overrides) {
        block.append(key).push_back(L'=');
        block.append(value).push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// CHECK framework
// ---------------------------------------------------------------------------
void check(bool ok, std::string_view what) {
    std::lock_guard<std::mutex> lock(g_check_mutex);
    ++g_checks;
    if (!ok) {
        ++g_failures;
        if (g_failure_msgs.size() < 40) g_failure_msgs.emplace_back(what);
        std::fprintf(stderr, "[FAIL] %.*s\n", static_cast<int>(what.size()), what.data());
    }
}

void logf(const char* fmt, ...) {
    std::va_list args;
    va_start(args, fmt);
    std::vfprintf(stdout, fmt, args);
    va_end(args);
    std::fflush(stdout);
}

int report(const char* suite) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - g_start)
                        .count();
    if (g_failures == 0) {
        std::printf("[PASS] %s: %d checks, 0 failed, %lld ms\n", suite, g_checks,
                    static_cast<long long>(ms));
        return 0;
    }
    std::printf("[FAIL] %s: %d checks, %d failed, %lld ms\n", suite, g_checks, g_failures,
                static_cast<long long>(ms));
    for (const std::string& m : g_failure_msgs) std::printf("  - %s\n", m.c_str());
    return 1;
}

// ---------------------------------------------------------------------------
// TempDir / env isolation
// ---------------------------------------------------------------------------
TempDir::TempDir(std::string_view name) {
    std::error_code ec;
    std::filesystem::path root = std::filesystem::temp_directory_path(ec);
    if (ec) root = ".";
    path_ = root / "vibezoo_native_tests" / std::string(name);
    std::filesystem::remove_all(path_, ec);
    ec.clear();
    std::filesystem::create_directories(path_, ec);
    // CI runners expose %TEMP% in 8.3 short-name form (C:\Users\RUNNER~1\...)
    // while the code under test canonicalizes paths to long names; normalize
    // the sandbox root so literal path comparisons and workspace-key
    // derivation agree on every machine.
    const std::filesystem::path canon = std::filesystem::weakly_canonical(path_, ec);
    if (!ec && !canon.empty()) path_ = canon;
}

std::filesystem::path TempDir::sub(std::string_view rel) const {
    const std::filesystem::path p = path_ / std::string(rel);
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return p;
}

void isolate_user_env(const std::filesystem::path& home) {
    std::error_code ec;
    std::filesystem::create_directories(home / "AppData" / "Roaming", ec);
    std::filesystem::create_directories(home / "AppData" / "Local", ec);
    const std::wstring w = home.wstring();
    SetEnvironmentVariableW(L"USERPROFILE", w.c_str());
    SetEnvironmentVariableW(L"VIBEZOO_HOME", w.c_str());
    SetEnvironmentVariableW(L"APPDATA", (home / L"AppData" / L"Roaming").wstring().c_str());
    SetEnvironmentVariableW(L"LOCALAPPDATA", (home / L"AppData" / L"Local").wstring().c_str());
    // MSVC getenv() reads the CRT's cached environment, which
    // SetEnvironmentVariableW does NOT update. Mirror the overrides through
    // _putenv_s so in-process home_dir()/vibezoo_home() hit the sandbox too
    // (child processes already inherit the Win32 block updated above).
    // Sandbox paths are ASCII on this machine, so narrow conversion is safe.
    const std::string narrow = home.string();
    _putenv_s("USERPROFILE", narrow.c_str());
    _putenv_s("VIBEZOO_HOME", narrow.c_str());
    _putenv_s("APPDATA", (home / "AppData" / "Roaming").string().c_str());
    _putenv_s("LOCALAPPDATA", (home / "AppData" / "Local").string().c_str());
}

std::filesystem::path exe_path() { return std::filesystem::path(VIBEZOO_EXE_PATH); }

// ---------------------------------------------------------------------------
// run_exe
// ---------------------------------------------------------------------------
RunResult run_exe(const std::filesystem::path& exe, const std::vector<std::wstring>& args,
                  const std::filesystem::path& cwd, int timeout_ms) {
    RunResult result;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE stdin_r = nullptr, stdin_w = nullptr;
    HANDLE stdout_r = nullptr, stdout_w = nullptr;
    HANDLE stderr_r = nullptr, stderr_w = nullptr;
    if (!CreatePipe(&stdin_r, &stdin_w, &sa, 0) || !CreatePipe(&stdout_r, &stdout_w, &sa, 0) ||
        !CreatePipe(&stderr_r, &stderr_w, &sa, 0)) {
        result.err = "CreatePipe failed";
        return result;
    }
    SetHandleInformation(stdin_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdout_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderr_r, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = L"\"" + to_wide(exe) + L"\"";
    for (const std::wstring& a : args) cmd += L" " + quote_arg(a);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_r;
    si.hStdOutput = stdout_w;
    si.hStdError = stderr_w;
    PROCESS_INFORMATION pi{};

    std::wstring env_block = build_env_block({});
    const std::wstring cwd_str = to_wide(cwd);
    const Stopwatch sw;
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                   env_block.data(), cwd.empty() ? nullptr : cwd_str.c_str(), &si,
                                   &pi);
    CloseHandle(stdin_r);
    CloseHandle(stdout_w);
    CloseHandle(stderr_w);
    if (!ok) {
        CloseHandle(stdin_w);
        CloseHandle(stdout_r);
        CloseHandle(stderr_r);
        result.err = "CreateProcessW failed for " + exe.string();
        return result;
    }
    CloseHandle(stdin_w);  // EOF for CLI commands

    auto drain = [](HANDLE h, std::string& out) {
        char buf[4096];
        DWORD got = 0;
        while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0) out.append(buf, got);
    };
    drain(stdout_r, result.out);
    drain(stderr_r, result.err);
    CloseHandle(stdout_r);
    CloseHandle(stderr_r);

    const DWORD wait = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeout_ms));
    if (wait == WAIT_TIMEOUT) {
        result.timed_out = true;
        TerminateProcess(pi.hProcess, 99);
        WaitForSingleObject(pi.hProcess, 3000);
        result.exit_code = 99;
    } else {
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        result.exit_code = code;
    }
    result.ms = sw.elapsed_ms();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return result;
}

// ---------------------------------------------------------------------------
// ChildSession
// ---------------------------------------------------------------------------
std::unique_ptr<ChildSession> ChildSession::spawn(const std::filesystem::path& exe,
                                                  const std::vector<std::wstring>& args,
                                                  const std::filesystem::path& cwd,
                                                  const EnvOverrides& env_overrides,
                                                  std::string* error) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE stdin_r = nullptr, stdin_w = nullptr;
    HANDLE stdout_r = nullptr, stdout_w = nullptr;
    HANDLE stderr_r = nullptr, stderr_w = nullptr;
    if (!CreatePipe(&stdin_r, &stdin_w, &sa, 0) || !CreatePipe(&stdout_r, &stdout_w, &sa, 0) ||
        !CreatePipe(&stderr_r, &stderr_w, &sa, 0)) {
        if (error) *error = "CreatePipe failed";
        return nullptr;
    }
    SetHandleInformation(stdin_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdout_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderr_r, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = L"\"" + to_wide(exe) + L"\"";
    for (const std::wstring& a : args) cmd += L" " + quote_arg(a);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_r;
    si.hStdOutput = stdout_w;
    si.hStdError = stderr_w;
    PROCESS_INFORMATION pi{};

    std::wstring env_block = build_env_block(env_overrides);
    const std::wstring cwd_str = to_wide(cwd);
    const BOOL ok =
        CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env_block.data(),
                       cwd.empty() ? nullptr : cwd_str.c_str(), &si, &pi);
    CloseHandle(stdin_r);
    CloseHandle(stdout_w);
    CloseHandle(stderr_w);
    if (!ok) {
        CloseHandle(stdin_w);
        CloseHandle(stdout_r);
        CloseHandle(stderr_r);
        if (error) *error = "CreateProcessW failed for " + exe.string();
        return nullptr;
    }

    auto session = std::unique_ptr<ChildSession>(new ChildSession());
    session->process_ = pi.hProcess;
    session->stdin_write_ = stdin_w;
    session->stdout_read_ = stdout_r;
    session->stderr_read_ = stderr_r;
    session->pid_ = pi.dwProcessId;
    session->running_.store(true);
    CloseHandle(pi.hThread);
    session->stdout_thread_ = std::thread(&ChildSession::pump_stdout, session.get());
    session->stderr_thread_ = std::thread(&ChildSession::pump_stderr, session.get());
    return session;
}

ChildSession::~ChildSession() {
    if (running_.load()) {
        close_stdin();
        WaitForSingleObject(static_cast<HANDLE>(process_), 1500);
        if (running_.load()) {
            TerminateProcess(static_cast<HANDLE>(process_), 99);
            WaitForSingleObject(static_cast<HANDLE>(process_), 3000);
        }
    }
    if (stdout_thread_.joinable()) stdout_thread_.join();
    if (stderr_thread_.joinable()) stderr_thread_.join();
    if (stdin_write_ != nullptr) CloseHandle(static_cast<HANDLE>(stdin_write_));
    if (stdout_read_ != nullptr) CloseHandle(static_cast<HANDLE>(stdout_read_));
    if (stderr_read_ != nullptr) CloseHandle(static_cast<HANDLE>(stderr_read_));
    if (process_ != nullptr) CloseHandle(static_cast<HANDLE>(process_));
}

void ChildSession::pump_stdout() {
    HANDLE h = static_cast<HANDLE>(stdout_read_);
    char buf[8192];
    std::string pending;
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0) {
        pending.append(buf, got);
        std::size_t nl = 0;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            std::lock_guard<std::mutex> lock(mutex_);
            lines_.push_back(std::move(line));
            cv_.notify_all();
        }
    }
    if (!pending.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        lines_.push_back(std::move(pending));
        cv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stdout_eof_ = true;
    }
    cv_.notify_all();
    running_.store(false);
}

void ChildSession::pump_stderr() {
    HANDLE h = static_cast<HANDLE>(stderr_read_);
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        stderr_buf_.append(buf, got);
    }
}

bool ChildSession::send_line(std::string_view utf8_line) {
    std::string frame(utf8_line);
    frame.push_back('\n');
    return send_raw(frame);
}

bool ChildSession::send_raw(std::string_view bytes) {
    if (stdin_write_ == nullptr || stdin_closed_.load()) return false;
    HANDLE h = static_cast<HANDLE>(stdin_write_);
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(bytes.size() - offset, 1u << 20));
        if (!WriteFile(h, bytes.data() + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool ChildSession::read_line(std::string& line, int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    const bool got = cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                  [&] { return !lines_.empty() || stdout_eof_; });
    if (!got || lines_.empty()) return false;
    line = std::move(lines_.front());
    lines_.pop_front();
    lock.unlock();
    // Zoo Code NDJSON contract: stdout lines are LF-only, never CRLF.
    if (line.find('\r') != std::string::npos) {
        check(false, "raw CR byte found in stdout NDJSON line");
    }
    return true;
}

void ChildSession::close_stdin() {
    if (stdin_write_ != nullptr && !stdin_closed_.exchange(true)) {
        CloseHandle(static_cast<HANDLE>(stdin_write_));
        stdin_write_ = nullptr;
    }
}

bool ChildSession::wait_exit(int timeout_ms, long long* exit_code) {
    HANDLE h = static_cast<HANDLE>(process_);
    if (WaitForSingleObject(h, static_cast<DWORD>(timeout_ms)) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    GetExitCodeProcess(h, &code);
    if (exit_code != nullptr) *exit_code = code;
    running_.store(false);
    return true;
}

std::string ChildSession::stderr_text() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stderr_buf_;
}

// ---------------------------------------------------------------------------
// NDJSON helpers
// ---------------------------------------------------------------------------
RpcReply rpc_roundtrip(ChildSession& s, const json& req, int timeout_ms) {
    RpcReply reply;
    if (!s.send_line(req.dump())) {
        reply.error = "send failed (stdin closed)";
        return reply;
    }
    std::string line;
    if (!s.read_line(line, timeout_ms)) {
        reply.error = "timeout waiting for reply";
        return reply;
    }
    reply.msg = json::parse(line, nullptr, false);
    if (reply.msg.is_discarded()) {
        reply.error = "invalid JSON reply: " + line.substr(0, 200);
        return reply;
    }
    reply.ok = true;
    return reply;
}

bool do_initialize(ChildSession& s, int id, std::string* error) {
    json req = {{"jsonrpc", "2.0"},
                {"id", id},
                {"method", "initialize"},
                {"params",
                 {{"protocolVersion", "2025-11-25"},
                  {"clientInfo", {{"name", "vibezoo-native-tests"}, {"version", "0.17.0"}}},
                  {"capabilities", json::object()}}}};
    for (int attempt = 0; attempt < 4; ++attempt) {
        RpcReply reply = rpc_roundtrip(s, req);
        if (!reply.ok) {
            if (error) *error = reply.error;
            return false;
        }
        if (reply.msg.contains("id") && reply.msg["id"] == id) {
            if (!reply.msg.contains("result")) {
                if (error) *error = "initialize returned error: " + reply.msg.dump();
                return false;
            }
            const json& result = reply.msg["result"];
            if (!result.contains("protocolVersion") ||
                result["protocolVersion"].get<std::string>() != "2025-11-25") {
                if (error) *error = "protocolVersion not echoed: " + result.dump();
                return false;
            }
            if (!result.contains("serverInfo") || result["serverInfo"].value("name", "") != "vibezoo") {
                if (error) *error = "bad serverInfo: " + result.dump();
                return false;
            }
            break;
        }
    }
    json note = {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}};
    if (!s.send_line(note.dump())) {
        if (error) *error = "failed to send notifications/initialized";
        return false;
    }
    return true;
}

RpcReply tool_call(ChildSession& s, int id, std::string_view tool, const json& args,
                   int timeout_ms) {
    json req = {{"jsonrpc", "2.0"},
                {"id", id},
                {"method", "tools/call"},
                {"params", {{"name", std::string(tool)}, {"arguments", args}}}};
    return rpc_roundtrip(s, req, timeout_ms);
}

std::string result_text(const RpcReply& r) {
    if (!r.ok || !r.msg.contains("result")) return {};
    const json& result = r.msg["result"];
    if (!result.contains("content") || !result["content"].is_array() ||
        result["content"].empty()) {
        return {};
    }
    const json& first = result["content"][0];
    if (!first.contains("text") || !first["text"].is_string()) return {};
    return first["text"].get<std::string>();
}

bool result_is_error(const RpcReply& r) {
    if (!r.ok || !r.msg.contains("result")) return false;
    const auto it = r.msg["result"].find("isError");
    return it != r.msg["result"].end() && it->is_boolean() && it->get<bool>();
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------
void write_text(const std::filesystem::path& p, std::string_view content) {
    std::error_code ec;
    const std::filesystem::path io_path = vibezoo::platform::path_for_io(p);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(vibezoo::platform::path_for_io(p.parent_path()), ec);
    }
    HANDLE h = CreateFileW(io_path.wstring().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "[FAIL] cannot write %s\n", p.string().c_str());
        ++g_failures;
        return;
    }
    DWORD written = 0;
    WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
}

std::string read_text(const std::filesystem::path& p) {
    HANDLE h = CreateFileW(vibezoo::platform::path_for_io(p).wstring().c_str(), GENERIC_READ,
                           FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    std::string out(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!out.empty()) {
        ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
    }
    out.resize(got);
    CloseHandle(h);
    return out;
}

void make_multilang_workspace(const std::filesystem::path& ws) {
    write_text(ws / "src" / "app.ts",
               "import { helper } from \"./util\";\n"
               "\n"
               "export function mainEntry(n: number): number {\n"
               "  const label = \"app entry\";\n"
               "  return helper(n);\n"
               "}\n");
    write_text(ws / "src" / "util.ts",
               "import { mainEntry } from \"./app\";\n"
               "\n"
               "export function helper(n: number): number {\n"
               "  // TODO: tighten numeric bounds\n"
               "  return n + 1;\n"
               "}\n"
               "\n"
               "export const roundTrip = mainEntry;\n");
    write_text(ws / "mod.py",
               "def py_helper(a):\n"
               "    return a + 1\n"
               "\n"
               "\n"
               "def py_main(a):\n"
               "    return py_helper(a)\n");
    write_text(ws / "native" / "lib.hpp", "#pragma once\nint cpp_helper(int a);\n");
    write_text(ws / "native" / "lib.cpp",
               "#include \"lib.hpp\"\n"
               "\n"
               "int cpp_helper(int a) {\n"
               "    return a + 1;\n"
               "}\n");
}

std::vector<std::uint8_t> solid_png(int width, int height, int r, int g, int b) {
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(height) * (1 + width * 3));
    std::size_t pos = 0;
    for (int y = 0; y < height; ++y) {
        raw[pos++] = 0;  // filter: none
        for (int x = 0; x < width; ++x) {
            raw[pos++] = static_cast<std::uint8_t>(r);
            raw[pos++] = static_cast<std::uint8_t>(g);
            raw[pos++] = static_cast<std::uint8_t>(b);
        }
    }
    mz_ulong bound = mz_compressBound(static_cast<mz_ulong>(raw.size()));
    std::vector<std::uint8_t> idat(bound);
    mz_ulong idat_len = bound;
    if (mz_compress(idat.data(), &idat_len, raw.data(), static_cast<mz_ulong>(raw.size())) !=
        MZ_OK) {
        return {};
    }
    idat.resize(idat_len);

    auto be32 = [](std::uint32_t v, std::uint8_t* out) {
        out[0] = static_cast<std::uint8_t>(v >> 24);
        out[1] = static_cast<std::uint8_t>(v >> 16);
        out[2] = static_cast<std::uint8_t>(v >> 8);
        out[3] = static_cast<std::uint8_t>(v);
    };
    auto chunk = [&](const char* type, const std::uint8_t* data, std::size_t len,
                     std::vector<std::uint8_t>& out) {
        std::uint8_t header[8];
        be32(static_cast<std::uint32_t>(len), header);
        std::memcpy(header + 4, type, 4);
        out.insert(out.end(), header, header + 8);
        out.insert(out.end(), data, data + len);
        mz_ulong crc = mz_crc32(0, reinterpret_cast<const mz_uint8*>(type), 4);
        crc = mz_crc32(crc, data, len);
        std::uint8_t crc_bytes[4];
        be32(static_cast<std::uint32_t>(crc), crc_bytes);
        out.insert(out.end(), crc_bytes, crc_bytes + 4);
    };

    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::uint8_t ihdr[13] = {};
    be32(static_cast<std::uint32_t>(width), ihdr);
    be32(static_cast<std::uint32_t>(height), ihdr + 4);
    ihdr[8] = 8;   // bit depth
    ihdr[9] = 2;   // color type: truecolor
    chunk("IHDR", ihdr, sizeof(ihdr), png);
    chunk("IDAT", idat.data(), idat.size(), png);
    chunk("IEND", nullptr, 0, png);
    return png;
}

std::size_t count_files(const std::filesystem::path& root, std::string_view ext) {
    std::error_code ec;
    std::size_t count = 0;
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ext) ++count;
    }
    return count;
}

int count_processes_named(const std::wstring& exe_name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    int count = 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snap, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exe_name.c_str()) == 0) ++count;
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
    return count;
}

bool pid_alive(unsigned long pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h == nullptr) return false;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok != 0 && code == STILL_ACTIVE;
}

}  // namespace vztest
