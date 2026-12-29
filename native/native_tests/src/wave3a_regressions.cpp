#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "ast/workspace_walker.hpp"
#include "harness.hpp"
#include "install/installer.hpp"
#include "mcp/mcp_stdio.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "tools/tool_audit.hpp"
#include "tools/tool_code_graph.hpp"
#include "tools/tool_common.hpp"
#include "tools/tool_inspect_file.hpp"
#include "tools/tool_refactor.hpp"
#include "tools/tool_web.hpp"
#include "tools/tool_whiteboard.hpp"
#include "web/charset.hpp"
#include "web/http_client.hpp"

namespace vibezoo::web {
// Internal helpers defined in http_client.cpp / http_client_win32.cpp,
// declared here for direct regression coverage (FIX-002/003/050/051).
bool sockaddr_is_denied(const SOCKADDR_STORAGE& storage);
bool parse_web_proxy(std::string_view raw, int& mode_out, std::string& host_port,
                     std::string& userinfo, std::string& error);
int redirect_origin_verdict(const ParsedUrl& from, const ParsedUrl& to, int status,
                            bool has_credentials, bool has_body);
}  // namespace vibezoo::web

namespace {

using vztest::json;
namespace fs = std::filesystem;

void test_confinement(const fs::path& root) {
    vibezoo::mcp::ServerContext ctx;
    const fs::path ws = root / "confinement_ws";
    const fs::path outside = root / "outside.txt";
    vztest::write_text(ws / "ascii.ts", "export function ascii(): number { return 1; }\n");
    vztest::write_text(outside, "outside original\n");
    fs::current_path(ws);

    bool audit_rejected = false;
    try {
        vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", "ascii.ts"}, {"file_path", "../outside.txt"}},
            ctx);
    } catch (const std::exception& e) {
        audit_rejected = std::string(e.what()).find("escapes workspace") != std::string::npos;
    }
    VZ_CHECK_MSG(audit_rejected, "bare-file target rejects ../ audit read");

    bool patch_rejected = false;
    try {
        vibezoo::tools::handle_refactor(
            {{"action", "patch"},
             {"target_path", "ascii.ts"},
             {"path", "../outside.txt"},
             {"diff", "<<<<<<< SEARCH\noutside original\n=======\noutside changed\n>>>>>>> REPLACE"},
             {"dry_run", false}},
            ctx);
    } catch (const std::exception& e) {
        patch_rejected = std::string(e.what()).find("escapes workspace") != std::string::npos;
    }
    VZ_CHECK_MSG(patch_rejected, "bare-file target rejects ../ patch write");
    VZ_CHECK(vztest::read_text(outside) == "outside original\n");

    bool missing_reported = false;
    try {
        vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", "ascii.ts"}, {"file_path", "missing.txt"}}, ctx);
    } catch (const std::exception& e) {
        missing_reported = std::string(e.what()).find("file not found:") != std::string::npos;
    }
    VZ_CHECK_MSG(missing_reported, "missing file is distinct from confinement failure");

    bool traversal_rejected = false;
    try {
        (void)vibezoo::tools::resolve_workspace_root(std::string("sub/../ascii.ts"));
    } catch (const std::exception&) {
        traversal_rejected = true;
    }
    VZ_CHECK_MSG(traversal_rejected, "target_path containing .. is rejected");
    VZ_CHECK(!vibezoo::tools::path_is_within({}, ws));
    fs::current_path(root);
}

void test_junction(const fs::path& root) {
    vibezoo::mcp::ServerContext ctx;
    const fs::path ws = root / "junction_ws";
    const fs::path outside = root / "junction_outside";
    vztest::write_text(ws / "inside.ts",
                       "export function junctionVictim(): number { return 1; }\n");
    vztest::write_text(outside / "secret.ts",
                       "export function junctionVictim(): number { return 2; }\n");
    const fs::path link = ws / "linked";
    const vztest::RunResult made = vztest::run_exe(
        L"cmd.exe", {L"/c", L"mklink", L"/J", link.wstring(), outside.wstring()}, root, 15000);
    VZ_CHECK_MSG(made.exit_code == 0, "junction fixture created: " + made.err);
    if (made.exit_code != 0) return;
    VZ_CHECK(fs::is_directory(link));

    const auto files = vibezoo::ast::walk_workspace(ws);
    VZ_CHECK_MSG(files.size() == 1 && files.front().filename() == "inside.ts",
                 "walker skips junction directory");
    const auto outline = vibezoo::tools::handle_code_graph(
        {{"action", "outline"}, {"target_path", ws.string()}}, ctx);
    VZ_CHECK_MSG(outline.text.find("secret.ts") == std::string::npos,
                 "outline does not read through junction");

    const auto renamed = vibezoo::tools::handle_refactor(
        {{"action", "rename_symbol"},
         {"target_path", ws.string()},
         {"symbol", "junctionVictim"},
         {"new_name", "junctionRenamed"},
         {"dry_run", false}},
        ctx);
    VZ_CHECK_MSG(!renamed.is_error, "rename succeeds for confined file: " + renamed.text);
    VZ_CHECK(vztest::read_text(outside / "secret.ts").find("junctionVictim") != std::string::npos);
    VZ_CHECK(vztest::read_text(ws / "inside.ts").find("junctionRenamed") != std::string::npos);
}

void test_paths_and_long_path(const fs::path& root) {
    const std::string korean = "한글/경로/파일.ts";
    const fs::path roundtrip = vibezoo::platform::path_from_utf8(korean);
    VZ_CHECK(vibezoo::platform::path_to_utf8(roundtrip) == korean);
    VZ_CHECK(roundtrip.is_relative());

    fs::path long_path = root / "long_path_ws";
    std::string component(28, 'a');
    for (int i = 0; i < 9; ++i) long_path /= component + std::to_string(i);
    const fs::path long_file = long_path / "outline.ts";
    vztest::write_text(long_file, "export function longPathSymbol(): number { return 7; }\n");
    VZ_CHECK_MSG(long_file.string().size() > 300, "long fixture exceeds 300 chars");

    std::string spawn_error;
    const vztest::EnvOverrides env = {};
    auto session = vztest::ChildSession::spawn(vztest::exe_path(), {L"serve-stdio"}, root, env,
                                               &spawn_error);
    VZ_CHECK_MSG(session != nullptr, "spawn long-path server: " + spawn_error);
    if (!session) return;
    std::string init_error;
    VZ_CHECK(vztest::do_initialize(*session, 1, &init_error));
    auto outline = vztest::tool_call(*session, 2, "vz_code_graph",
                                    {{"action", "outline"}, {"target_path", long_file.string()}});
    const std::string outline_text = vztest::result_text(outline);
    VZ_CHECK_MSG(!vztest::result_is_error(outline) &&
                     outline_text.find("longPathSymbol") != std::string::npos,
                 "long-path outline returns real output: " + outline_text);
    auto audit = vztest::tool_call(*session, 3, "vz_audit",
                                  {{"action", "file"},
                                   {"target_path", long_path.string()},
                                   {"file_path", long_file.string()}});
    const std::string audit_text = vztest::result_text(audit);
    VZ_CHECK_MSG(!vztest::result_is_error(audit) &&
                     (audit_text.find("longPathSymbol") != std::string::npos ||
                      audit_text.find("Files audited") != std::string::npos),
                 "long-path audit returns real output: " + audit_text);
    session->close_stdin();
    long long code = -1;
    session->wait_exit(5000, &code);
}

void test_graph(const fs::path& root) {
    vibezoo::mcp::ServerContext ctx;
    const fs::path ws = root / "graph_ws";
    vztest::write_text(ws / "a.ts",
                       "import { b } from \"./b\";\nexport function a(): number { return b(); }\n");
    vztest::write_text(ws / "b.ts",
                       "import { c } from \"./c\";\nexport function b(): number { return c(); }\n");
    vztest::write_text(ws / "c.ts", "export function c(): number { return 1; }\n");
    vztest::write_text(ws / "x.ts", "export function duplicate(): number { return 1; }\n");
    vztest::write_text(ws / "y.ts", "export function duplicate(): number { return 2; }\n");
    vztest::write_text(ws / "comments.ts",
                       "// commentedOnly\nconst text = \"commentedOnly\";\n"
                       "export function commentedOnly(): number { return 1; }\n");
    fs::current_path(ws);

    auto impact = vibezoo::tools::handle_code_graph(
        {{"action", "impact"}, {"target_path", "a.ts"}, {"symbol", "c"}},
        ctx);
    VZ_CHECK_MSG(impact.text.find("Caller (hop 1)") != std::string::npos &&
                     impact.text.find("Caller (hop 2)") != std::string::npos &&
                     impact.text.find("`a`") != std::string::npos,
                 "impact with file target keeps workspace-wide hop-2 callers: " + impact.text);

    auto graph = vibezoo::tools::handle_code_graph(
        {{"action", "call_graph"}, {"symbol", "duplicate"}}, ctx);
    VZ_CHECK_MSG(graph.text.find("x.ts::duplicate") != std::string::npos &&
                     graph.text.find("y.ts::duplicate") != std::string::npos,
                 "same-named functions stay file-qualified: " + graph.text);

    auto refs = vibezoo::tools::handle_code_graph(
        {{"action", "references"}, {"symbol", "commentedOnly"}},
        ctx);
    VZ_CHECK_MSG(refs.text.find("Definitions: 1, usages: 0") != std::string::npos,
                 "references exclude comments and strings: " + refs.text);
    fs::current_path(root);
}

void test_git_impact(const fs::path& root) {
    vibezoo::mcp::ServerContext ctx;
    const fs::path repo = root / "git_impact_repo";
    const fs::path korean = repo / "한글파일.ts";
    vztest::write_text(korean, "export function gitVictim(): number { return 1; }\n");
    const std::wstring git = vibezoo::platform::resolve_executable(L"git");
    if (git.empty()) {
        vztest::logf("[wave3a] git impact test skipped: git unavailable\n");
        return;
    }
    auto git_run = [&](const std::vector<std::wstring>& args) {
        return vztest::run_exe(git, args, repo, 60000).exit_code;
    };
    VZ_CHECK(git_run({L"init"}) == 0);
    VZ_CHECK(git_run({L"add", L"-A"}) == 0);
    VZ_CHECK(git_run({L"-c", L"user.email=t@e", L"-c", L"user.name=t", L"commit", L"-m", L"v1"}) == 0);
    vztest::write_text(korean, "export function gitVictim(): number { return 2; }\n");
    fs::current_path(repo);
    auto impact = vibezoo::tools::handle_code_graph(
        {{"action", "impact"}, {"git_diff", true}}, ctx);
    VZ_CHECK_MSG(impact.text.find("한글파일.ts") != std::string::npos,
                 "git -z impact parses Korean filename: " + impact.text);

    const fs::path plain = root / "not_a_repo";
    vztest::write_text(plain / "a.ts", "export function a(): void {}\n");
    fs::current_path(plain);
    auto no_git = vibezoo::tools::handle_code_graph(
        {{"action", "impact"}, {"git_diff", true}}, ctx);
    VZ_CHECK_MSG(no_git.text.find("No changed files") != std::string::npos,
                 "impact emits a note when git has no changes: " + no_git.text);
    fs::current_path(root);
}

void test_ddg_and_proxy() {
    const std::string fixture =
        "<html><body>"
        "<a class=\"result__a\" href=\"//duckduckgo.com/l/?uddg=https%3A%2F%2Fexample.com%2Fone\">First &amp; Result</a>"
        "<a class=\"result__snippet\">First snippet</a>"
        "<a class=\"result__a\" href=\"//duckduckgo.com/l/?uddg=https%3A%2F%2Fexample.com%2Ftwo\">Second Result</a>"
        "<a class=\"result__snippet\">Second snippet</a>"
        "</body></html>";
    const auto hits = vibezoo::tools::parse_ddg_html(fixture, 5);
    VZ_CHECK_MSG(hits.size() == 2, "DDG fixture parses two results");
    if (hits.size() == 2) {
        VZ_CHECK(hits[0].title == "First & Result");
        VZ_CHECK(hits[0].url == "https://example.com/one");
        VZ_CHECK(hits[1].title == "Second Result");
        VZ_CHECK(hits[1].url == "https://example.com/two");
    }
    VZ_CHECK(vibezoo::tools::ddg_empty_page_message("<p>No results found.</p>").empty());
    const std::string challenge = vibezoo::tools::ddg_empty_page_message("<p>captcha anomaly</p>");
    VZ_CHECK_MSG(challenge.find("DDG challenge") != std::string::npos &&
                     challenge.find("markup may have changed") != std::string::npos,
                 "DDG challenge page is distinguished");

    const std::string unchanged = vibezoo::tools::with_system_proxy_hint(
        "WinHttpReceiveResponse failed (WinHTTP error 12002)", "connect", false, false);
    VZ_CHECK(unchanged == "WinHttpReceiveResponse failed (WinHTTP error 12002)");
    const std::string hinted = vibezoo::tools::with_system_proxy_hint(
        "WinHttpReceiveResponse failed (WinHTTP error 12002)", "connect", true, false);
    VZ_CHECK_MSG(hinted.find("a system proxy is configured") != std::string::npos &&
                     hinted.find("VIBEZOO_WEB_PROXY=host:port") != std::string::npos,
                 "proxy hint is appended only for direct connect failures");
    VZ_CHECK(vibezoo::tools::with_system_proxy_hint("failed", "connect", true, true) == "failed");
}

void test_direct_http() {
    WSADATA wsa{};
    VZ_CHECK(::WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    VZ_CHECK(listener != INVALID_SOCKET);
    if (listener == INVALID_SOCKET) return;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    VZ_CHECK(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    VZ_CHECK(::listen(listener, 1) == 0);
    int size = sizeof(address);
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
    std::thread server([&] {
        SOCKET client = ::accept(listener, nullptr, nullptr);
        if (client != INVALID_SOCKET) {
            char request[4096];
            (void)::recv(client, request, sizeof(request), 0);
            const char response[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
            (void)::send(client, response, sizeof(response) - 1, 0);
            ::closesocket(client);
        }
    });
    const std::string url = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/";
    vibezoo::web::HttpClientOptions options;
    options.allow_local_network = true;
    options.use_proxy = false;
    const auto response = vibezoo::web::http_get(url, options);
    VZ_CHECK_MSG(response.ok && response.status == 200 && response.body == "ok",
                 "direct HTTP transport still works without proxy: " + response.error);
    server.join();
    ::closesocket(listener);
    ::WSACleanup();
}

void test_capture_and_ocr(const fs::path& root) {
    const auto png = vztest::solid_png(48, 48, 255, 0, 0);
    std::string error;
    const std::string report = vibezoo::tools::build_screenshot_analysis(png, error);
    VZ_CHECK_MSG(report.find("### SYSTEM_VISION_REPORT_V3") != std::string::npos &&
                     report.find("### OCR Text Extraction") != std::string::npos,
                 "capture analysis emits vision report and OCR section: " + error);

    const fs::path ws = root / "ocr_ws";
    vztest::write_text(ws / "red.png", std::string_view(reinterpret_cast<const char*>(png.data()), png.size()));
    const fs::path empty_bin = root / "empty_bin";
    std::error_code ec;
    fs::create_directories(empty_bin, ec);
    std::string spawn_error;
    auto session = vztest::ChildSession::spawn(
        vztest::exe_path(), {L"serve-stdio"}, ws, {{L"PATH", empty_bin.wstring()}}, &spawn_error);
    VZ_CHECK_MSG(session != nullptr, "spawn OCR-skip server: " + spawn_error);
    if (!session) return;
    std::string init_error;
    VZ_CHECK(vztest::do_initialize(*session, 1, &init_error));
    auto result = vztest::tool_call(*session, 2, "vz_inspect_file",
                                   {{"action", "analyze"}, {"file_path", "red.png"}, {"include_image", false}});
    VZ_CHECK_MSG(vztest::result_text(result).find("OCR skipped: tesseract not found on PATH") != std::string::npos,
                 "inspect image reports missing tesseract explicitly: " + vztest::result_text(result));
    session->close_stdin();
    long long code = -1;
    session->wait_exit(5000, &code);
}

void test_registry_contention(const fs::path& root) {
    const fs::path home = root / "registry_home";
    vztest::isolate_user_env(home);
    const vztest::EnvOverrides env = {
        {L"USERPROFILE", home.wstring()}, {L"VIBEZOO_HOME", home.wstring()},
        {L"APPDATA", (home / L"AppData" / L"Roaming").wstring()}};
    std::string spawn_error;
    auto first = vztest::ChildSession::spawn(vztest::exe_path(), {L"serve-stdio"}, root, env, &spawn_error);
    auto second = vztest::ChildSession::spawn(vztest::exe_path(), {L"serve-stdio"}, root, env, &spawn_error);
    VZ_CHECK_MSG(first && second, "spawn two registry writers: " + spawn_error);
    if (!first || !second) return;
    std::string init_error;
    VZ_CHECK(vztest::do_initialize(*first, 1, &init_error));
    VZ_CHECK(vztest::do_initialize(*second, 2, &init_error));
    for (int i = 0; i < 15; ++i) {
        auto a = vztest::tool_call(*first, 10 + i, "vz_code_graph", json::object());
        auto b = vztest::tool_call(*second, 100 + i, "vz_code_graph", json::object());
        VZ_CHECK(vztest::result_is_error(a));
        VZ_CHECK(vztest::result_is_error(b));
    }
    first->close_stdin();
    second->close_stdin();
    long long code_a = -1, code_b = -1;
    VZ_CHECK(first->wait_exit(5000, &code_a));
    VZ_CHECK(second->wait_exit(5000, &code_b));
    const json registry = json::parse(vztest::read_text(home / ".vibezoo-errors" / "registry.json"), nullptr, false);
    VZ_CHECK_MSG(registry.is_array() && registry.size() >= 25,
                 "two-process registry retains at least 25 of 30 errors");
    VZ_CHECK_MSG(first->stderr_text().find("[INFO]") == std::string::npos &&
                     second->stderr_text().find("[INFO]") == std::string::npos,
                 "concurrent registry writes drop no records");
}

void test_uninstall(const fs::path& root) {
    const fs::path settings = root / "uninstall_settings" / "mcp_settings.json";
    vztest::write_text(settings,
                       R"({"mcpServers":{"vibezoo":{"command":"vibezoo"},"foreign":{"command":"keep"}},"other":1})");
    const fs::path modes = settings.parent_path() / "custom_modes.yaml";
    vztest::write_text(modes,
                       "customModes:\n"
                       "  - slug: foreign-mode\n"
                       "    name: Foreign\n"
                       "    roleDefinition: keep me\n"
                       "  - slug: code\n"
                       "    name: VibeZoo Code\n"
                       "someKey: value\n");
    auto run = vztest::run_exe(vztest::exe_path(),
                               {L"uninstall", L"--tools", L"zoo-code", L"--zoo-settings",
                                settings.wstring(), L"--json"}, root, 30000);
    VZ_CHECK_MSG(run.exit_code == 0, "uninstall exits 0: " + run.err);
    const json report = json::parse(run.out, nullptr, false);
    VZ_CHECK_MSG(!report.is_discarded() && report.value("status", "") == "uninstalled",
                 "uninstall JSON reports uninstalled");
    const json mcp = json::parse(vztest::read_text(settings), nullptr, false);
    VZ_CHECK_MSG(mcp["mcpServers"].value("vibezoo", json()).is_null() &&
                     mcp["mcpServers"].value("foreign", json()).is_object(),
                 "uninstall removes vibezoo and preserves foreign MCP server");
    const std::string modes_after = vztest::read_text(modes);
    VZ_CHECK_MSG(modes_after.find("slug: foreign-mode") != std::string::npos &&
                     modes_after.find("roleDefinition: keep me") != std::string::npos &&
                     modes_after.find("someKey: value") != std::string::npos &&
                     modes_after.find("slug: code") == std::string::npos,
                 "uninstall preserves foreign modes verbatim: " + modes_after);
    std::size_t backups = 0;
    for (const auto& entry : fs::directory_iterator(settings.parent_path())) {
        if (entry.path().filename().string().find(".bak.") != std::string::npos) ++backups;
    }
    VZ_CHECK_MSG(backups >= 2, "uninstall backs up settings and modes");
    auto again = vztest::run_exe(vztest::exe_path(),
                                 {L"uninstall", L"--tools", L"zoo-code", L"--zoo-settings",
                                  settings.wstring(), L"--json"}, root, 30000);
    VZ_CHECK_MSG(again.exit_code == 0, "second uninstall exits 0");
    const json second_report = json::parse(again.out, nullptr, false);
    VZ_CHECK_MSG(second_report.value("status", "") == "unchanged", "second uninstall is idempotent");
}

// ---------------------------------------------------------------------------
// Web transport hardening regressions (FIX-002, FIX-003, FIX-048, FIX-050,
// FIX-051, FIX-052, FIX-053, FIX-081).
// ---------------------------------------------------------------------------

std::string lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::size_t count_occurrences(const std::string& haystack, const std::string& needle) {
    std::size_t count = 0;
    for (std::size_t pos = haystack.find(needle); pos != std::string::npos;
         pos = haystack.find(needle, pos + needle.size())) {
        ++count;
    }
    return count;
}

bool contains_ci(const std::string& haystack, const std::string& needle_lower) {
    return lower_copy(haystack).find(needle_lower) != std::string::npos;
}

class ScopedEnvW {
public:
    ScopedEnvW(const wchar_t* name, const wchar_t* value) : name_(name) {
        wchar_t buffer[2048];
        const DWORD n = ::GetEnvironmentVariableW(name, buffer, 2048);
        if (n > 0 && n < 2048) {
            original_.assign(buffer, n);
            had_original_ = true;
        }
        ::SetEnvironmentVariableW(name, value);
    }
    ~ScopedEnvW() {
        ::SetEnvironmentVariableW(name_.c_str(), had_original_ ? original_.c_str() : nullptr);
    }
    ScopedEnvW(const ScopedEnvW&) = delete;
    ScopedEnvW& operator=(const ScopedEnvW&) = delete;

private:
    std::wstring name_;
    std::wstring original_;
    bool had_original_ = false;
};

// Minimal loopback HTTP server for transport-level assertions: serves one
// canned response per accepted connection and records every request.
struct MockHttpServer {
    SOCKET listener = INVALID_SOCKET;
    int port = 0;
    std::thread worker;
    std::string captured;
    int connections = 0;
    int responses_per_connection = 1;

    bool start(std::vector<std::string> responses, int wait_ms) {
        listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
        if (::listen(listener, 4) != 0) return false;
        int size = sizeof(addr);
        ::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &size);
        port = ntohs(addr.sin_port);
        if (responses.empty()) responses.emplace_back();
        const int per_connection = std::max(1, responses_per_connection);
        MockHttpServer* self = this;
        worker = std::thread([self, responses, wait_ms, per_connection] {
            std::size_t index = 0;
            while (index < responses.size()) {
                fd_set set;
                FD_ZERO(&set);
                FD_SET(self->listener, &set);
                timeval tv{wait_ms / 1000, (wait_ms % 1000) * 1000};
                if (::select(0, &set, nullptr, nullptr, &tv) <= 0) break;
                const SOCKET client = ::accept(self->listener, nullptr, nullptr);
                if (client == INVALID_SOCKET) break;
                ++self->connections;
                for (int r = 0; r < per_connection && index < responses.size(); ++r, ++index) {
                    std::string request;
                    char buf[4096];
                    while (request.find("\r\n\r\n") == std::string::npos) {
                        fd_set rs;
                        FD_ZERO(&rs);
                        FD_SET(client, &rs);
                        timeval rtv{1, 0};
                        if (::select(0, &rs, nullptr, nullptr, &rtv) <= 0) break;
                        const int n = ::recv(client, buf, sizeof(buf), 0);
                        if (n <= 0) break;
                        request.append(buf, static_cast<std::size_t>(n));
                    }
                    if (request.empty()) break;
                    self->captured += request;
                    self->captured += "\n---sep---\n";
                    if (!responses[index].empty()) {
                        (void)::send(client, responses[index].data(),
                                     static_cast<int>(responses[index].size()), 0);
                    }
                }
                ::closesocket(client);
            }
        });
        return true;
    }

    void finish() {
        if (worker.joinable()) worker.join();
        if (listener != INVALID_SOCKET) {
            ::closesocket(listener);
            listener = INVALID_SOCKET;
        }
    }

    ~MockHttpServer() { finish(); }
};

void test_web_transport_hardening() {
    using namespace vibezoo::web;
    WSADATA wsa{};
    VZ_CHECK(::WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    // --- FIX-002: sockaddr_is_denied fail-closed matrix ---
    {
        SOCKADDR_STORAGE unknown{};
        unknown.ss_family = AF_UNSPEC;
        VZ_CHECK_MSG(sockaddr_is_denied(unknown), "sockaddr_is_denied(AF_UNSPEC) fails closed");
        unknown.ss_family = AF_UNIX;
        VZ_CHECK_MSG(sockaddr_is_denied(unknown), "sockaddr_is_denied(AF_UNIX) fails closed");
        unknown.ss_family = 0x1234;
        VZ_CHECK_MSG(sockaddr_is_denied(unknown), "sockaddr_is_denied(unknown family) fails closed");

        SOCKADDR_STORAGE v4{};
        v4.ss_family = AF_INET;
        auto* sa4 = reinterpret_cast<sockaddr_in*>(&v4);
        sa4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        VZ_CHECK_MSG(sockaddr_is_denied(v4), "sockaddr_is_denied(127.0.0.1) denied");
        const std::uint8_t public_ip[4] = {93, 184, 216, 34};
        std::memcpy(&sa4->sin_addr, public_ip, 4);
        VZ_CHECK_MSG(!sockaddr_is_denied(v4), "sockaddr_is_denied(93.184.216.34) allowed");

        SOCKADDR_STORAGE v6{};
        v6.ss_family = AF_INET6;
        auto* sa6 = reinterpret_cast<sockaddr_in6*>(&v6);
        sa6->sin6_addr = in6addr_loopback;
        VZ_CHECK_MSG(sockaddr_is_denied(v6), "sockaddr_is_denied(::1) denied");
        const std::uint8_t public_v6[16] = {0x26, 0x06, 0x28, 0x00, 0x02, 0x20, 0x00, 0x01,
                                            0x02, 0x48, 0x18, 0x93, 0x25, 0xc8, 0x19, 0x46};
        std::memcpy(&sa6->sin6_addr, public_v6, 16);
        VZ_CHECK_MSG(!sockaddr_is_denied(v6), "sockaddr_is_denied(public v6) allowed");
    }

    // --- FIX-050: newly denied ranges, parse_url hardening, IDN ---
    {
        auto denied4 = [](std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
            const std::uint8_t ip[4] = {a, b, c, d};
            return is_ipv4_denied(ip);
        };
        VZ_CHECK_MSG(denied4(198, 18, 0, 1), "198.18.0.0/15 denied");
        VZ_CHECK_MSG(denied4(198, 19, 255, 254), "198.19.255.254 denied");
        VZ_CHECK_MSG(denied4(192, 0, 0, 8), "192.0.0.0/24 denied");
        VZ_CHECK_MSG(denied4(192, 0, 2, 1), "192.0.2.0/24 denied");
        VZ_CHECK_MSG(denied4(198, 51, 100, 7), "198.51.100.0/24 denied");
        VZ_CHECK_MSG(denied4(203, 0, 113, 9), "203.0.113.0/24 denied");
        VZ_CHECK_MSG(denied4(192, 88, 99, 2), "192.88.99.0/24 denied");
        VZ_CHECK_MSG(!denied4(93, 184, 216, 34), "93.184.216.34 allowed");
        VZ_CHECK_MSG(!denied4(192, 0, 3, 1), "192.0.3.1 allowed");
        VZ_CHECK_MSG(!denied4(198, 51, 101, 1), "198.51.101.1 allowed");
        VZ_CHECK_MSG(!denied4(203, 0, 112, 1), "203.0.112.1 allowed");

        const char* const ipv6_denied[] = {"2002:7f00:1::",
                                           "2001:0000:4136:e378:8000:63bf:3fff:fdd2",
                                           "fec0::1",
                                           "100::1",
                                           "2001:db8::1",
                                           "64:ff9b:1::7f00:1",
                                           "::ffff:127.0.0.1",
                                           "64:ff9b::7f00:1"};
        for (const char* text : ipv6_denied) {
            std::uint8_t ip[16] = {};
            VZ_CHECK_MSG(::inet_pton(AF_INET6, text, ip) == 1, std::string("inet_pton ") + text);
            VZ_CHECK_MSG(is_ipv6_denied(ip), std::string("ipv6 denied: ") + text);
        }
        std::uint8_t public6[16] = {};
        VZ_CHECK(::inet_pton(AF_INET6, "2606:2800:220:1:248:1893:25c8:1946", public6) == 1);
        VZ_CHECK_MSG(!is_ipv6_denied(public6), "public ipv6 allowed");

        const std::pair<const char*, const char*> url_cases[] = {
            {"http://[2002:7f00:1::]/", "ssrf_blocked"},
            {"http://[64:ff9b:1::7f00:1]/", "ssrf_blocked"},
            {"http://198.18.0.1/", "ssrf_blocked"},
            {"http://evil.com\\127.0.0.1/", "bad_url"},
            {"http://localhost/", "ssrf_blocked"},
            {"http://printer.internal/", "ssrf_blocked"},
            {"http://host:80:90/", "bad_url"},
            {"http://::1/", "bad_url"},
            {"http://[::1]:80:90/", "bad_url"},
        };
        for (const auto& c : url_cases) {
            const UrlValidation v = validate_url_and_resolve_ip(c.first, false);
            VZ_CHECK_MSG(!v.ok && v.error_code == c.second,
                         std::string("validate ") + c.first + " -> " + v.error_code + " (want " +
                             c.second + ")");
        }

        const UrlValidation idn = validate_url_and_resolve_ip("http://B\303\274cher.invalid/", false);
        VZ_CHECK_MSG(idn.parsed.host == "xn--bcher-kva.invalid",
                     "IDN host converted to Punycode: " + idn.parsed.host);
        const UrlValidation bad_idn =
            validate_url_and_resolve_ip("http://bad_ho\305\241t\303\251.invalid/", false);
        VZ_CHECK_MSG(!bad_idn.ok && bad_idn.error_code == "bad_url",
                     "STD3-violating IDN rejected: " + bad_idn.error_code);
    }

    // --- FIX-048: header validation at http_request and perform_http_once ---
    {
        HttpRequest req;
        req.url = "http://127.0.0.1/";
        req.headers = {{"X-Test", "foo\r\nX-Injected: 1"}};
        const HttpResponse r = http_request(req, HttpClientOptions{});
        VZ_CHECK_MSG(!r.ok && r.error_code == "bad_header",
                     "CRLF header value rejected at http_request: " + r.error_code);
        req.headers = {{"Bad Name", "ok"}};
        const HttpResponse r2 = http_request(req, HttpClientOptions{});
        VZ_CHECK_MSG(!r2.ok && r2.error_code == "bad_header", "space in header name rejected");
        req.headers = {{"X-Test", std::string("a\0b", 3)}};
        const HttpResponse r3 = http_request(req, HttpClientOptions{});
        VZ_CHECK_MSG(!r3.ok && r3.error_code == "bad_header", "NUL in header value rejected");
        req.headers = {{"X-Test", "safe"}};
        const HttpResponse r4 = http_request(req, HttpClientOptions{});
        VZ_CHECK_MSG(r4.error_code != "bad_header", "valid headers pass validation");

        const ParsedUrl parsed = parse_url("http://127.0.0.1:9/");
        HttpRequest direct = req;
        direct.headers = {{"X-Test", "foo\nbar"}};
        const HttpResponse r5 = perform_http_once(direct, HttpClientOptions{}, parsed);
        VZ_CHECK_MSG(!r5.ok && r5.error_code == "bad_header",
                     "LF header value rejected in perform_http_once: " + r5.error_code);
    }

    // --- FIX-051: VIBEZOO_WEB_PROXY grammar ---
    {
        int mode = -1;
        std::string hp;
        std::string ui;
        std::string err;
        for (const char* off : {"", "0", "false", "OFF", "no", "  false  "}) {
            VZ_CHECK_MSG(parse_web_proxy(off, mode, hp, ui, err) && mode == 0,
                         std::string("proxy disabled for '") + off + "'");
        }
        for (const char* on : {"1", "true", "on", "auto", "SYSTEM"}) {
            VZ_CHECK_MSG(parse_web_proxy(on, mode, hp, ui, err) && mode == 1,
                         std::string("automatic proxy for '") + on + "'");
        }
        VZ_CHECK_MSG(parse_web_proxy("http://user:pass@proxy.corp:8080", mode, hp, ui, err) &&
                         mode == 2 && hp == "proxy.corp:8080" && ui == "user:pass",
                     "named proxy with credentials parsed");
        VZ_CHECK_MSG(parse_web_proxy("proxy.corp:3128", mode, hp, ui, err) && mode == 2 &&
                         hp == "proxy.corp:3128" && ui.empty(),
                     "bare host:port proxy parsed");
        VZ_CHECK_MSG(parse_web_proxy("http://proxy.corp:8080", mode, hp, ui, err) && mode == 2 &&
                         hp == "proxy.corp:8080" && ui.empty(),
                     "http:// proxy parsed");
        VZ_CHECK_MSG(parse_web_proxy("http://[::1]:8080", mode, hp, ui, err) && mode == 2 &&
                         hp == "[::1]:8080",
                     "bracketed IPv6 proxy parsed");
        for (const char* bad : {"socks5://proxy:1080", "http://proxy.corp", "http://user@proxy:8080",
                                "host:notaport", "host:70000", "http://:8080",
                                "proxy.corp:8080/path"}) {
            VZ_CHECK_MSG(!parse_web_proxy(bad, mode, hp, ui, err) && !err.empty(),
                         std::string("malformed proxy rejected with error: ") + bad);
        }
    }

    // --- FIX-003: redirect decision state machine ---
    {
        const ParsedUrl https_a = parse_url("https://a.example/x");
        const ParsedUrl https_a_default_port = parse_url("https://a.example:443/y");
        const ParsedUrl https_b = parse_url("https://b.example/x");
        const ParsedUrl http_a = parse_url("http://a.example/x");
        const ParsedUrl https_a_alt_port = parse_url("https://a.example:8443/x");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, https_a_default_port, 302, true, true) == 0,
                     "same-origin (default port) keeps headers and body");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, https_b, 302, true, false) == 1,
                     "cross-origin redirect strips credentials");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, https_a_alt_port, 302, true, false) == 1,
                     "port change is cross-origin");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, http_a, 302, true, false) == 2,
                     "HTTPS->HTTP with credentials refused");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, http_a, 307, false, true) == 2,
                     "HTTPS->HTTP with body refused");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, http_a, 302, false, false) == 1,
                     "HTTPS->HTTP without secrets is a cross-origin strip");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, https_b, 307, false, true) == 3,
                     "cross-origin 307 with body refused");
        VZ_CHECK_MSG(redirect_origin_verdict(https_a, https_a_default_port, 307, false, true) == 0,
                     "same-origin 307 with body allowed");
    }

    // --- FIX-053: charset normalization (pure) ---
    {
        const std::string hangul("한글", 6);
        const std::string cp949_hangul("\xC7\xD1\xB1\xDB", 4);
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html; charset=euc-kr", cp949_hangul) == hangul,
                     "EUC-KR/CP949 body transcoded to UTF-8");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html; charset=ks_c_5601-1987", cp949_hangul) ==
                         hangul,
                     "ks_c_5601-1987 alias mapped to CP949");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html; charset=cp949", cp949_hangul) == hangul,
                     "cp949 charset label mapped");
        const std::string sjis_nihon("\x93\xFA\x96\x7B", 4);
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html; charset=Shift_JIS", sjis_nihon) == std::string("日本", 6),
                     "Shift-JIS body transcoded to UTF-8");
        const std::string utf16le("\xFF\xFE\x5C\xD5\x00\xAE", 6);
        VZ_CHECK_MSG(normalize_body_to_utf8("text/plain", utf16le) == hangul,
                     "UTF-16LE BOM body decoded to UTF-8");
        const std::string utf16be("\xFE\xFF\xD5\x5C\xAE\x00", 6);
        VZ_CHECK_MSG(normalize_body_to_utf8("text/plain", utf16be) == hangul,
                     "UTF-16BE BOM body decoded to UTF-8");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/plain", std::string("\xEF\xBB\xBF" "abc", 6)) ==
                         "abc",
                     "UTF-8 BOM stripped");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html",
                                            "<meta charset=\"euc-kr\">" + cp949_hangul) ==
                         "<meta charset=\"euc-kr\">" + hangul,
                     "meta charset declaration honored");
        VZ_CHECK_MSG(
            normalize_body_to_utf8(
                "text/html",
                "<html><head><meta http-equiv=\"Content-Type\" content=\"text/html; charset=euc-kr\">"
                "</head>" +
                    cp949_hangul)
                    .find(hangul) != std::string::npos,
            "meta http-equiv content-type charset honored");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html; charset=windows-1252", "caf\xE9") == std::string("café"),
                     "windows-1252 body transcoded");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html", hangul) == hangul,
                     "valid UTF-8 passes through unchanged");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html", cp949_hangul) == hangul,
                     "undeclared CP949 body decoded by heuristic fallback");
        VZ_CHECK_MSG(normalize_body_to_utf8("text/html; charset=euc-kr", utf16le) == hangul,
                     "BOM outranks the Content-Type charset");
        VZ_CHECK(is_textual_content_type("text/html; charset=utf-8"));
        VZ_CHECK(is_textual_content_type("application/json"));
        VZ_CHECK(is_textual_content_type("application/xhtml+xml"));
        VZ_CHECK(!is_textual_content_type("application/octet-stream"));
        VZ_CHECK(!is_textual_content_type("image/png"));
    }

    // --- FIX-002: pre-connect callback aborts a loopback peer before send ---
    {
        MockHttpServer server;
        VZ_CHECK(server.start({""}, 1200));
        HttpRequest req;
        req.url = "http://127.0.0.1:" + std::to_string(server.port) + "/";
        const ParsedUrl parsed = parse_url(req.url);
        HttpClientOptions options;  // direct transport, local network denied
        const HttpResponse resp = perform_http_once(req, options, parsed);
        server.finish();
        VZ_CHECK_MSG(!resp.ok && resp.blocked_by_ssrf && resp.error_code == "dns_rebinding",
                     "pre-connect callback blocks loopback peer: " + resp.error_code + " " +
                         resp.error);
        VZ_CHECK_MSG(server.captured.empty(),
                     "blocked peer never receives request bytes (TCP payload pre-send abort)");
    }

    // --- FIX-051: VIBEZOO_WEB_PROXY=false disables the proxy, keeps peer check ---
    {
        ScopedEnvW env_guard(L"VIBEZOO_WEB_PROXY", L"false");
        MockHttpServer server;
        VZ_CHECK(server.start({""}, 1200));
        HttpRequest req;
        req.url = "http://127.0.0.1:" + std::to_string(server.port) + "/";
        const ParsedUrl parsed = parse_url(req.url);
        HttpClientOptions options;
        options.use_proxy = true;  // what tool_web sets for any non-empty value
        const HttpResponse resp = perform_http_once(req, options, parsed);
        server.finish();
        VZ_CHECK_MSG(!resp.ok && resp.blocked_by_ssrf,
                     "VIBEZOO_WEB_PROXY=false keeps the peer SSRF check: " + resp.error_code + " " +
                         resp.error);
        VZ_CHECK_MSG(server.captured.empty(), "disabled proxy sends no request bytes to the peer");
    }

    // --- FIX-051: explicit named proxy serves a target that cannot resolve locally ---
    {
        MockHttpServer proxy_server;
        VZ_CHECK(proxy_server.start(
            {"HTTP/1.1 200 OK\r\nContent-Length: 7\r\nConnection: close\r\n\r\nproxied"}, 5000));
        const std::wstring proxy_value =
            L"http://127.0.0.1:" + std::to_wstring(proxy_server.port);
        ScopedEnvW env_guard(L"VIBEZOO_WEB_PROXY", proxy_value.c_str());
        HttpRequest req;
        // .invalid never resolves: reaching the proxy proves local DNS was skipped.
        req.url = "http://intranet.invalid/secret";
        const HttpResponse resp = http_request(req, HttpClientOptions{});
        proxy_server.finish();
        VZ_CHECK_MSG(resp.ok && resp.status == 200 && resp.body == "proxied",
                     "named proxy serves an unresolvable target: " + resp.error_code + " " +
                         resp.error);
        VZ_CHECK_MSG(lower_copy(proxy_server.captured).find("get http://intranet.invalid/secret") !=
                         std::string::npos,
                     "proxy received absolute-form request: " +
                         proxy_server.captured.substr(0, 120));
    }

    // --- FIX-051: proxy URL credentials are sent as Proxy-Authorization: Basic ---
    {
        MockHttpServer auth_proxy;
        VZ_CHECK(auth_proxy.start(
            {"HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nauth"}, 5000));
        const std::wstring proxy_value =
            L"http://user:pass@127.0.0.1:" + std::to_wstring(auth_proxy.port);
        ScopedEnvW env_guard(L"VIBEZOO_WEB_PROXY", proxy_value.c_str());
        const HttpResponse resp = http_get("http://intranet.invalid/secret2", HttpClientOptions{});
        auth_proxy.finish();
        VZ_CHECK_MSG(resp.ok && resp.status == 200 && resp.body == "auth",
                     "named proxy with credentials succeeds: status=" +
                         std::to_string(resp.status) + " err=" + resp.error_code + " " + resp.error);
        // base64("user:pass") = dXNlcjpwYXNz (lowercased for the case-insensitive find)
        VZ_CHECK_MSG(lower_copy(auth_proxy.captured).find("proxy-authorization: basic dxnlcjpwyxnz") !=
                         std::string::npos,
                     "proxy got Proxy-Authorization: Basic from WinHttpSetCredentials");
    }

    // --- FIX-003: live redirects on loopback ---
    {
        HttpClientOptions options;
        options.allow_local_network = true;

        // Cross-origin redirect strips credential headers.
        MockHttpServer target;
        VZ_CHECK(target.start({"HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\ndone"},
                              5000));
        MockHttpServer origin;
        const std::string location = "http://127.0.0.1:" + std::to_string(target.port) + "/capture";
        VZ_CHECK(origin.start({"HTTP/1.1 302 Found\r\nLocation: " + location +
                                   "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"},
                              5000));
        HttpRequest req;
        req.url = "http://127.0.0.1:" + std::to_string(origin.port) + "/start";
        req.headers = {{"Authorization", "Bearer secret-token"},
                       {"Cookie", "sid=abc"},
                       {"x-api-key", "key-123"},
                       {"X-Keep", "yes"}};
        const HttpResponse resp = http_request(req, options);
        origin.finish();
        target.finish();
        VZ_CHECK_MSG(resp.ok && resp.status == 200 && resp.body == "done" && resp.redirects == 1,
                     "cross-origin redirect followed: " + resp.error_code + " " + resp.error);
        VZ_CHECK_MSG(contains_ci(origin.captured, "authorization: bearer secret-token"),
                     "first origin received the credential header");
        const std::string target_lower = lower_copy(target.captured);
        VZ_CHECK_MSG(target_lower.find("authorization") == std::string::npos,
                     "Authorization stripped on cross-origin redirect");
        VZ_CHECK_MSG(target_lower.find("cookie:") == std::string::npos,
                     "Cookie stripped on cross-origin redirect");
        VZ_CHECK_MSG(target_lower.find("x-api-key") == std::string::npos,
                     "x-api-key stripped on cross-origin redirect");
        VZ_CHECK_MSG(target_lower.find("x-keep: yes") != std::string::npos,
                     "non-sensitive header kept on cross-origin redirect");

        // Same-origin redirect keeps the credential header across both hops.
        MockHttpServer same;
        VZ_CHECK(same.start(
            {"HTTP/1.1 302 Found\r\nLocation: /final\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
             "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok"},
            5000));
        HttpRequest req2;
        req2.url = "http://127.0.0.1:" + std::to_string(same.port) + "/start";
        req2.headers = {{"Authorization", "Bearer same-origin-token"}};
        const HttpResponse resp2 = http_request(req2, options);
        same.finish();
        VZ_CHECK_MSG(resp2.ok && resp2.status == 200 && resp2.body == "ok" && resp2.redirects == 1,
                     "same-origin redirect works: " + resp2.error_code + " " + resp2.error);
        VZ_CHECK_MSG(same.connections == 2 &&
                         count_occurrences(lower_copy(same.captured),
                                           "authorization: bearer same-origin-token") == 2,
                     "same-origin redirect keeps Authorization on both hops");

        // Cross-origin 307 with a body is refused before contacting the target.
        MockHttpServer body_target;
        VZ_CHECK(body_target.start({""}, 800));
        MockHttpServer body_origin;
        VZ_CHECK(body_origin.start(
            {"HTTP/1.1 307 Temporary Redirect\r\nLocation: http://127.0.0.1:" +
                 std::to_string(body_target.port) +
                 "/x\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"},
            5000));
        HttpRequest post_req;
        post_req.method = "POST";
        post_req.url = "http://127.0.0.1:" + std::to_string(body_origin.port) + "/submit";
        post_req.body = "secret-body";
        post_req.headers = {{"Content-Type", "text/plain"}};
        const HttpResponse post_resp = http_request(post_req, options);
        body_origin.finish();
        body_target.finish();
        VZ_CHECK_MSG(!post_resp.ok && post_resp.error_code == "cross_origin_redirect_body",
                     "cross-origin 307 with body refused: " + post_resp.error_code);
        VZ_CHECK_MSG(body_target.connections == 0 && body_target.captured.empty(),
                     "refused redirect never contacts the second origin");
    }

    // --- FIX-053 / FIX-081: transport integration on loopback ---
    {
        const std::string cp949_hangul("\xC7\xD1\xB1\xDB", 4);
        MockHttpServer charset_server;
        VZ_CHECK(charset_server.start(
            {"HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=euc-kr\r\nContent-Length: 4\r\n"
             "Connection: close\r\n\r\n" +
             cp949_hangul},
            5000));
        HttpClientOptions options;
        options.allow_local_network = true;
        const HttpResponse charset_resp =
            http_get("http://127.0.0.1:" + std::to_string(charset_server.port) + "/", options);
        charset_server.finish();
        VZ_CHECK_MSG(charset_resp.ok && charset_resp.body == std::string("한글", 6),
                     "perform_http_once normalizes an EUC-KR body to UTF-8: " + charset_resp.error);

        MockHttpServer bare302;
        VZ_CHECK(bare302.start(
            {"HTTP/1.1 302 Found\r\nContent-Length: 4\r\nConnection: close\r\n\r\nbody"}, 5000));
        const HttpResponse b302 =
            http_get("http://127.0.0.1:" + std::to_string(bare302.port) + "/", options);
        bare302.finish();
        VZ_CHECK_MSG(b302.ok && b302.status == 302 && b302.body == "body",
                     "bare 302 without Location returns its body: " + b302.error_code + " " +
                         b302.error);

        MockHttpServer enc_server;
        VZ_CHECK(enc_server.start(
            {"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok"}, 5000));
        HttpRequest enc_req;
        enc_req.url = "http://127.0.0.1:" + std::to_string(enc_server.port) + "/";
        enc_req.headers = {{"Accept-Encoding", "gzip, br"}};
        const HttpResponse enc_resp = http_request(enc_req, options);
        enc_server.finish();
        const std::string enc_lower = lower_copy(enc_server.captured);
        const std::size_t ae_pos = enc_lower.find("accept-encoding:");
        const std::size_t ae_end =
            ae_pos == std::string::npos ? std::string::npos : enc_lower.find("\r\n", ae_pos);
        const std::string ae_line = ae_pos == std::string::npos
                                        ? std::string()
                                        : enc_lower.substr(ae_pos, ae_end - ae_pos);
        VZ_CHECK_MSG(enc_resp.ok && ae_pos != std::string::npos &&
                         ae_line.find("br") == std::string::npos,
                     "custom Accept-Encoding: br stripped before send: [" + ae_line + "]");
    }

    ::WSACleanup();
}

}  // namespace

int main() {
    vztest::TempDir td("wave3a_regressions");
    const fs::path root = td.path();
    const fs::path home = td.sub("home");
    vztest::isolate_user_env(home);
    fs::current_path(root);
    test_confinement(root);
    test_junction(root);
    test_paths_and_long_path(root);
    test_graph(root);
    test_git_impact(root);
    test_ddg_and_proxy();
    test_direct_http();
    test_web_transport_hardening();
    test_capture_and_ocr(root);
    test_registry_contention(root);
    test_uninstall(root);
    return vztest::report("wave3a_regressions");
}
