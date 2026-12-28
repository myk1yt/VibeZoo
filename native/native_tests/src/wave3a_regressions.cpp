#include <algorithm>
#include <chrono>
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
#include "web/http_client.hpp"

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
    test_capture_and_ocr(root);
    test_registry_contention(root);
    test_uninstall(root);
    return vztest::report("wave3a_regressions");
}
