// Tier 3 -- cross-cutting: 4 concurrent serve-stdio sessions, Korean/UTF-8
// workspace paths, and the live Windows rename-aside self-upgrade while a
// serve-stdio session holds the installed binary (blueprint §10 Gate 1).
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "harness.hpp"

namespace {

using vztest::json;
using vztest::logf;

// One concurrent client: initialize -> tools/list -> outline -> ping, with a
// staggered sleep so the four sessions interleave on the wire.
void client_job(const std::filesystem::path& exe, const std::filesystem::path& ws,
                const vztest::EnvOverrides& env, int stagger_ms, std::string* error) {
    std::this_thread::sleep_for(std::chrono::milliseconds(stagger_ms));
    std::string spawn_error;
    auto session = vztest::ChildSession::spawn(exe, {L"serve-stdio"}, ws, env, &spawn_error);
    if (!session) {
        *error = "spawn failed: " + spawn_error;
        return;
    }
    vztest::ChildSession& s = *session;
    std::string err;
    if (!vztest::do_initialize(s, 1, &err)) {
        *error = "initialize: " + err;
        return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(stagger_ms % 7));
    vztest::RpcReply tools = vztest::rpc_roundtrip(
        s, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}, {"params", json::object()}});
    if (!tools.ok || tools.msg["result"]["tools"].size() != 6) {
        *error = "tools/list failed";
        return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds((stagger_ms * 3) % 11));
    vztest::RpcReply outline =
        vztest::tool_call(s, 3, "vz_code_graph",
                          {{"action", "outline"}, {"max_tokens", 4000}});
    if (!outline.ok || vztest::result_is_error(outline) ||
        vztest::result_text(outline).find("mainEntry") == std::string::npos) {
        *error = "outline failed: " + vztest::result_text(outline).substr(0, 200);
        return;
    }
    vztest::RpcReply ping =
        vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "ping"}});
    if (!ping.ok || !ping.msg.contains("result")) {
        *error = "ping failed";
        return;
    }
    s.close_stdin();
    long long code = -1;
    if (!s.wait_exit(5000, &code) || code != 0) {
        *error = "bad exit after EOF";
        return;
    }
    const std::string stderr_text = s.stderr_text();
    if (!stderr_text.empty()) {
        for (std::size_t p = 0; p < stderr_text.size();) {
            const std::size_t nl = stderr_text.find('\n', p);
            const std::string line =
                stderr_text.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
            if (!line.empty() && line.find("INFO") == std::string::npos) {
                *error = "non-INFO stderr: " + line;
                return;
            }
            if (nl == std::string::npos) break;
            p = nl + 1;
        }
    }
}

}  // namespace

int main() {
    vztest::TempDir td("tier3_cross");
    const std::filesystem::path home = td.sub("home");
    vztest::isolate_user_env(home);
    const std::filesystem::path exe = vztest::exe_path();

    // ---- 4 concurrent serve-stdio sessions --------------------------------
    {
        const std::filesystem::path ws = td.sub("ws");
        vztest::make_multilang_workspace(ws);
        vztest::EnvOverrides env = {
            {L"USERPROFILE", home.wstring()},
            {L"VIBEZOO_HOME", home.wstring()},
            {L"APPDATA", (home / "AppData" / "Roaming").wstring()},
        };
        std::vector<std::thread> threads;
        std::vector<std::string> errors(4);
        vztest::Stopwatch sw;
        for (int i = 0; i < 4; ++i) {
            threads.emplace_back(client_job, exe, ws, env, i * 15, &errors[i]);
        }
        for (auto& t : threads) t.join();
        for (int i = 0; i < 4; ++i) {
            VZ_CHECK_MSG(errors[i].empty(),
                         "concurrent client " + std::to_string(i + 1) + ": " + errors[i]);
        }
        logf("[tier3] 4x concurrent sessions: %lld ms\n", sw.elapsed_ms());
    }

    // ---- Korean / UTF-8 path workspace ------------------------------------
    {
        const std::filesystem::path ws = td.sub("ws_korean") / "한글 워크스페이스";
        std::error_code ec;
        std::filesystem::create_directories(ws, ec);
        vztest::write_text(ws / "한글파일.ts",
                           "export function koreanFixture(n: number): number {\n"
                           "  return n + 1;\n"
                           "}\n");
        vztest::EnvOverrides env = {
            {L"USERPROFILE", home.wstring()},
            {L"VIBEZOO_HOME", home.wstring()},
            {L"APPDATA", (home / "AppData" / "Roaming").wstring()},
        };
        std::string spawn_error;
        auto session = vztest::ChildSession::spawn(exe, {L"serve-stdio"}, ws, env, &spawn_error);
        VZ_CHECK_MSG(session != nullptr, "spawn in Korean dir: " + spawn_error);
        if (session) {
            std::string err;
            VZ_CHECK_MSG(vztest::do_initialize(*session, 1, &err), "korean init: " + err);
            vztest::RpcReply r =
                vztest::tool_call(*session, 2, "vz_code_graph",
                                  {{"action", "outline"}, {"max_tokens", 4000}});
            const std::string text = vztest::result_text(r);
            VZ_CHECK_MSG(!vztest::result_is_error(r),
                         "korean outline not isError: " + text.substr(0, 200));
            VZ_CHECK_MSG(text.find("koreanFixture") != std::string::npos,
                         "symbol inside Korean dir found: " + text.substr(0, 300));
            VZ_CHECK_MSG(text.find("한글파일.ts") != std::string::npos,
                         "UTF-8 Korean file name round-trips: " + text.substr(0, 300));
            session->close_stdin();
            long long code = -1;
            VZ_CHECK_MSG(session->wait_exit(5000, &code) && code == 0,
                         "korean session exit 0");
            logf("[tier3] Korean path outline done\n");
        }
    }

    // ---- live rename-aside self-upgrade -----------------------------------
    {
        const std::filesystem::path bin_dir = home / "bin";
        const std::filesystem::path settings =
            home / "AppData" / "Roaming" / "Code" / "User" / "globalStorage" /
            "zoocodeorganization.zoo-code" / "settings" / "mcp_settings.json";
        // Fresh install into the sandbox.
        vztest::RunResult install = vztest::run_exe(
            exe,
            {L"install", L"--tools", L"zoo-code", L"--bin-dir", bin_dir.wstring(),
             L"--zoo-settings", settings.wstring(), L"--json"},
            td.path(), 120000);
        VZ_CHECK_MSG(install.exit_code == 0,
                     "initial install exit 0: " + install.err.substr(0, 200));
#ifdef _WIN32
        const std::filesystem::path installed = bin_dir / "vibezoo.exe";
#else
        const std::filesystem::path installed = bin_dir / "vibezoo";
#endif
        VZ_CHECK_MSG(std::filesystem::exists(installed), "installed exe exists");

        // Hold the installed binary open with a live serve-stdio session.
        vztest::EnvOverrides env = {
            {L"USERPROFILE", home.wstring()},
            {L"VIBEZOO_HOME", home.wstring()},
            {L"APPDATA", (home / "AppData" / "Roaming").wstring()},
        };
        std::string spawn_error;
        auto session =
            vztest::ChildSession::spawn(installed, {L"serve-stdio"}, td.path(), env,
                                        &spawn_error);
        VZ_CHECK_MSG(session != nullptr, "spawn installed serve-stdio: " + spawn_error);
        if (session) {
            std::string err;
            VZ_CHECK_MSG(vztest::do_initialize(*session, 1, &err),
                         "installed session init: " + err);

            // Upgrade while the old binary is executing (rename-aside).
            vztest::RunResult upgrade = vztest::run_exe(
                exe,
                {L"install", L"--force", L"--tools", L"zoo-code", L"--bin-dir",
                 bin_dir.wstring(), L"--zoo-settings", settings.wstring(), L"--json"},
                td.path(), 120000);
            VZ_CHECK_MSG(upgrade.exit_code == 0,
                         "forced reinstall exit 0 while serve-stdio holds binary (exit " +
                             std::to_string(upgrade.exit_code) + "): " +
                             upgrade.err.substr(0, 300) + upgrade.out.substr(0, 300));
            json j = json::parse(upgrade.out, nullptr, false);
            if (!j.is_discarded()) {
                VZ_CHECK_MSG(j.value("status", "") != "failed",
                             "upgrade report status not failed");
            }

            // Close stdin: session must exit cleanly on the (possibly replaced) binary.
            vztest::Stopwatch eof;
            session->close_stdin();
            long long code = -1;
            const bool exited = session->wait_exit(5000, &code);
            VZ_CHECK_MSG(exited, "serve-stdio exited after upgrade");
            VZ_CHECK_MSG(code == 0, "serve-stdio exit code 0 after upgrade");
            logf("[tier3] EOF after live upgrade: %lld ms\n", eof.elapsed_ms());

            // Installed binary still functional.
            const vztest::RunResult ver = vztest::run_exe(installed, {L"--version"}, td.path());
            VZ_CHECK_MSG(ver.exit_code == 0 &&
                             ver.out.find(std::string("vibezoo ")) == 0,
                         "installed exe still runs --version: " + ver.out);
            VZ_CHECK_MSG(std::filesystem::exists(installed), "installed exe still exists");
            logf("[tier3] live rename-aside upgrade done\n");
        }
    }

    return vztest::report("tier3_cross");
}
