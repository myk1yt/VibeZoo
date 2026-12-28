// Tier 0 -- CLI surface: --version, list-tools, install, doctor (blueprint §10
// Gates 1-2 prerequisites). Everything runs against the real vibezoo.exe in
// an isolated %TEMP% sandbox.
#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

#include "harness.hpp"
#include "version.hpp"

namespace {

using vztest::json;
using vztest::logf;

const char* const kExpectedNames[6] = {"vz_code_graph", "vz_refactor",       "vz_audit",
                                       "vz_whiteboard", "vz_inspect_file",   "vz_web"};
const char* const kExpectedActions[6] = {
    "outline,references,call_graph,dependencies,impact", "patch,rename_symbol",
    "file,diff", "draw,read,capture", "list_uploads,analyze", "search,fetch"};

}  // namespace

int main() {
    vztest::TempDir td("tier0_selftest");
    const std::filesystem::path home = td.sub("home");
    vztest::isolate_user_env(home);
    const std::filesystem::path exe = vztest::exe_path();

    // ---- --version --------------------------------------------------------
    {
        const vztest::RunResult r = vztest::run_exe(exe, {L"--version"}, td.path());
        VZ_CHECK_MSG(r.exit_code == 0, "--version exit code == 0");
        VZ_CHECK_MSG(r.out == std::string("vibezoo ") + VIBEZOO_VERSION + "\n",
                     "--version prints 'vibezoo " VIBEZOO_VERSION "'");
        logf("[tier0] --version: %lld ms\n", r.ms);
    }

    // ---- --version --json -------------------------------------------------
    {
        const vztest::RunResult r = vztest::run_exe(exe, {L"--version", L"--json"}, td.path());
        VZ_CHECK(r.exit_code == 0);
        json j = json::parse(r.out, nullptr, false);
        VZ_CHECK_MSG(!j.is_discarded(), "--version --json parses");
        if (!j.is_discarded()) {
            VZ_CHECK(j.value("name", "") == "vibezoo");
            VZ_CHECK_MSG(j.value("version", "") == VIBEZOO_VERSION, "version field");
            VZ_CHECK_MSG(j.value("protocolVersion", "") == "2025-06-18",
                         "protocolVersion field");
            VZ_CHECK_MSG(j.value("toolCount", 0) == 6, "toolCount field == 6");
        }
    }

    // ---- config default / validate ---------------------------------------
    {
        const vztest::RunResult r = vztest::run_exe(exe, {L"config", L"default"}, td.path());
        VZ_CHECK_MSG(r.exit_code == 0 && r.err.empty(), "config default exits 0 with clean stderr");
        json j = json::parse(r.out, nullptr, false);
        VZ_CHECK_MSG(!j.is_discarded() && j["web"]["engines"].is_array() &&
                         j["web"]["engines"].size() == 2 &&
                         j["web"]["engines"][0]["name"] == "exa" &&
                         j["web"]["engines"][1]["name"] == "ddg",
                     "config default prints built-in exa/ddg JSON");
        VZ_CHECK_MSG(j["audit"]["entropy_threshold"] == 4.5 &&
                         j["refactor"]["fuzzy_threshold"] == 0.85,
                     "config default includes tool defaults");
    }
    {
        const vztest::RunResult missing = vztest::run_exe(exe, {L"config", L"validate"}, td.path());
        VZ_CHECK_MSG(missing.exit_code == 0, "config validate accepts a missing file");
        json valid = json::parse(missing.out, nullptr, false);
        VZ_CHECK_MSG(!valid.is_discarded() && valid.value("valid", false) &&
                         valid["errors"].empty(),
                     "missing config validates as built-in defaults");
        vztest::write_text(home / "config.json",
                           R"({"web":{"engines":[{"name":"bad","type":"json_api",)"
                           R"("url":"file:///x","results_path":"items","title_path":"title",)"
                           R"("link_path":"url","snippet_path":"description"}]}})");
        const vztest::RunResult invalid = vztest::run_exe(exe, {L"config", L"validate"}, td.path());
        VZ_CHECK_MSG(invalid.exit_code == 1, "config validate returns 1 for invalid config");
        json report = json::parse(invalid.out, nullptr, false);
        VZ_CHECK_MSG(!report.is_discarded() && !report.value("valid", true) &&
                         !report["errors"].empty(),
                     "config validate prints {valid:false,errors[]}");
    }
    {
        vztest::write_text(home / "config.json", "{garbage");
        std::string spawn_error;
        auto session = vztest::ChildSession::spawn(exe, {L"serve-stdio"}, td.path(), {},
                                                   &spawn_error);
        VZ_CHECK_MSG(session != nullptr, "spawn serve-stdio with garbage config");
        if (session) {
            std::string init_error;
            VZ_CHECK_MSG(vztest::do_initialize(*session, 1, &init_error),
                         "garbage config still initializes with defaults");
            session->close_stdin();
            long long code = -1;
            session->wait_exit(5000, &code);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            VZ_CHECK_MSG(code == 0, "garbage config server exits cleanly");
            VZ_CHECK_MSG(session->stderr_text().empty(),
                         "garbage config produces 0 stderr bytes in serve-stdio");
        }
        vztest::write_text(home / "config.json", "{}");
    }
    // ---- help system ------------------------------------------------------
    {
        const vztest::RunResult r = vztest::run_exe(exe, {L"--help"}, td.path());
        VZ_CHECK_MSG(r.exit_code == 0, "vibezoo --help exit 0");
        VZ_CHECK_MSG(r.err.empty(), "vibezoo --help writes nothing to stderr");
        VZ_CHECK_MSG(r.out.find("Usage:") != std::string::npos, "--help contains Usage:");
        for (const char* name : {"serve-stdio", "install", "uninstall", "doctor",
                                 "list-tools", "config", "error", "--version"}) {
            VZ_CHECK_MSG(r.out.find(name) != std::string::npos,
                         std::string("--help lists command ") + name);
        }
    }
    {
        const vztest::RunResult r = vztest::run_exe(exe, {L"-h"}, td.path());
        VZ_CHECK_MSG(r.exit_code == 0 && r.err.empty() &&
                         r.out.find("Usage:") != std::string::npos,
                     "vibezoo -h alias shows help");
    }
    {
        const vztest::RunResult r = vztest::run_exe(exe, {L"install", L"--help"}, td.path());
        VZ_CHECK_MSG(r.exit_code == 0 && r.err.empty(), "install --help exit 0");
        VZ_CHECK_MSG(r.out.find("--zoo-settings") != std::string::npos,
                     "install --help mentions --zoo-settings");
        VZ_CHECK_MSG(r.out.find("--no-modes") != std::string::npos,
                     "install --help mentions --no-modes");
        VZ_CHECK_MSG(r.out.find("--tools") != std::string::npos &&
                         r.out.find("--clean-project") != std::string::npos &&
                         r.out.find("--bin-dir") != std::string::npos &&
                         r.out.find("--dry-run") != std::string::npos &&
                         r.out.find("--force") != std::string::npos &&
                         r.out.find("--json") != std::string::npos,
                     "install --help lists every install flag");
    }
    {
        const vztest::RunResult r =
            vztest::run_exe(exe, {L"install", L"--badflag", L"--help"}, td.path());
        VZ_CHECK_MSG(r.exit_code == 0 && r.err.empty() &&
                         r.out.find("--zoo-settings") != std::string::npos,
                     "--help after an unknown flag still shows command help");
    }
    for (const wchar_t* cmd :
         {L"uninstall", L"doctor", L"list-tools", L"config", L"error", L"serve-stdio"}) {
        const vztest::RunResult r = vztest::run_exe(exe, {cmd, L"--help"}, td.path());
        VZ_CHECK_MSG(r.exit_code == 0 && r.err.empty() &&
                         r.out.find("Usage:") != std::string::npos,
                     "per-command --help exits 0 with usage");
    }
    {
        SetEnvironmentVariableW(L"VIBEZOO_LANG", L"ko");
        const vztest::RunResult r = vztest::run_exe(exe, {L"--help"}, td.path());
        SetEnvironmentVariableW(L"VIBEZOO_LANG", nullptr);
        VZ_CHECK_MSG(r.exit_code == 0, "VIBEZOO_LANG=ko --help exit 0");
        int korean_phrases = 0;
        for (const char* phrase : {"사용법", "명령", "설치", "제거", "문서"}) {
            if (r.out.find(phrase) != std::string::npos) ++korean_phrases;
        }
        VZ_CHECK_MSG(korean_phrases >= 3, "VIBEZOO_LANG=ko --help has >= 3 Korean phrases");
        VZ_CHECK_MSG(r.out.find("Usage:") == std::string::npos,
                     "VIBEZOO_LANG=ko --help is localized");
    }
    {
        const vztest::RunResult usage = vztest::run_exe(exe, {}, td.path());
        VZ_CHECK_MSG(usage.exit_code == 2, "bare vibezoo exits 2");
        VZ_CHECK_MSG(usage.out.empty(), "bare vibezoo keeps stdout empty");
        VZ_CHECK_MSG(usage.err.find("Usage: vibezoo <command> [flags]") != std::string::npos,
                     "bare vibezoo prints the full help to stderr");
        VZ_CHECK_MSG(usage.err.find("config default") != std::string::npos &&
                         usage.err.find("config validate") != std::string::npos,
                     "bare vibezoo help documents config default and config validate");
    }
    {
        const vztest::RunResult unknown = vztest::run_exe(exe, {L"frobnicate"}, td.path());
        VZ_CHECK_MSG(unknown.exit_code == 2 && unknown.out.empty(),
                     "unknown command exits 2 with empty stdout");
        VZ_CHECK_MSG(unknown.err.find("usage: vibezoo") != std::string::npos &&
                         unknown.err.find("Commands:") == std::string::npos,
                     "unknown command prints the one-line usage to stderr");
    }

    // ---- list-tools --json ------------------------------------------------
    {
        const vztest::RunResult r = vztest::run_exe(exe, {L"list-tools", L"--json"}, td.path());
        VZ_CHECK(r.exit_code == 0);
        json j = json::parse(r.out, nullptr, false);
        VZ_CHECK_MSG(!j.is_discarded(), "list-tools --json parses");
        if (!j.is_discarded()) {
            VZ_CHECK(j.value("version", "") == VIBEZOO_VERSION);
            VZ_CHECK(j.value("transport", "") == "stdio");
            VZ_CHECK_MSG(j.value("tool_count", 0) == 6, "list-tools tool_count == 6");
            const json& tools = j["tools"];
            VZ_CHECK_MSG(tools.is_array() && tools.size() == 6, "list-tools 6 entries");
            if (tools.is_array() && tools.size() == 6) {
                for (std::size_t i = 0; i < 6; ++i) {
                    VZ_CHECK_MSG(tools[i].value("name", "") == kExpectedNames[i],
                                 std::string("tool name order: ") + kExpectedNames[i]);
                    std::string actions;
                    for (const auto& a : tools[i]["actions"]) {
                        if (!actions.empty()) actions += ",";
                        actions += a.get<std::string>();
                    }
                    VZ_CHECK_MSG(actions == kExpectedActions[i],
                                 std::string("actions for ") + kExpectedNames[i] + ": " + actions);
                    // §7.1 contract: status only, no extra "ready" boolean field.
                    VZ_CHECK_MSG(tools[i].value("status", "") == "ready" &&
                                     !tools[i].contains("ready"),
                                 std::string("ready status for ") + kExpectedNames[i]);
                }
            }
        }
    }

    // ---- install into the sandbox ----------------------------------------
    const std::filesystem::path settings =
        home / "AppData" / "Roaming" / "Code" / "User" / "globalStorage" /
        "zoocodeorganization.zoo-code" / "settings" / "mcp_settings.json";
    const std::filesystem::path bin_dir = home / "bin";
    {
        const vztest::RunResult r =
            vztest::run_exe(exe,
                            {L"install", L"--tools", L"zoo-code", L"--bin-dir",
                             bin_dir.wstring(), L"--zoo-settings", settings.wstring(), L"--json"},
                            td.path(), 120000);
        VZ_CHECK_MSG(r.exit_code == 0,
                     "install exit 0 (got " + std::to_string(r.exit_code) + "): " + r.err);
        json j = json::parse(r.out, nullptr, false);
        VZ_CHECK_MSG(!j.is_discarded(), "install --json parses");
        if (!j.is_discarded()) {
            const std::string status = j.value("status", "");
            VZ_CHECK_MSG(status == "installed" || status == "unchanged",
                         "install status: " + status);
            VZ_CHECK_MSG(j["errors"].empty(), "install errors empty");
        }
        VZ_CHECK_MSG(std::filesystem::exists(bin_dir / "vibezoo.exe"),
                     "installed binary exists");
        VZ_CHECK_MSG(std::filesystem::exists(settings), "mcp_settings.json written");

        json mcp = json::parse(vztest::read_text(settings), nullptr, false);
        VZ_CHECK_MSG(!mcp.is_discarded(), "mcp_settings.json parses");
        if (!mcp.is_discarded()) {
            const json& entry = mcp["mcpServers"]["vibezoo"];
            VZ_CHECK_MSG(!entry.is_null(), "vibezoo MCP entry present");
            if (!entry.is_null()) {
                VZ_CHECK_MSG(entry.contains("command") && entry["command"].is_string(),
                             "entry.command is string");
                VZ_CHECK_MSG(entry["args"].is_array() && entry["args"].size() == 1 &&
                                 entry["args"][0] == "serve-stdio",
                             "entry.args == [serve-stdio]");
                const json& allow = entry["alwaysAllow"];
                VZ_CHECK_MSG(allow.is_array() && allow.size() == 6,
                             "alwaysAllow has 6 entries");
                if (allow.is_array() && allow.size() == 6) {
                    for (const char* name : kExpectedNames) {
                        const bool found =
                            std::any_of(allow.begin(), allow.end(), [&](const json& a) {
                                return a.is_string() && a.get<std::string>() == name;
                            });
                        VZ_CHECK_MSG(found, std::string("alwaysAllow contains ") + name);
                    }
                }
                for (const char* legacy : {"url", "type", "transport", "headers", "oauth"}) {
                    VZ_CHECK_MSG(entry.find(legacy) == entry.end(),
                                 std::string("no legacy key ") + legacy);
                }
            }
        }

        const std::filesystem::path modes =
            settings.parent_path() / "custom_modes.yaml";
        VZ_CHECK_MSG(std::filesystem::exists(modes), "custom_modes.yaml written");
        const std::string modes_text = vztest::read_text(modes);
        std::size_t slug_count = 0;
        for (std::size_t p = modes_text.find("slug: "); p != std::string::npos;
             p = modes_text.find("slug: ", p + 1)) {
            ++slug_count;
        }
        VZ_CHECK_MSG(slug_count == 6, "custom_modes has exactly 6 slugs");
        for (const char* slug :
             {"orchestrator-crow", "project-research", "architect", "code", "debug", "ask"}) {
            VZ_CHECK_MSG(modes_text.find(std::string("slug: ") + slug) != std::string::npos,
                         std::string("mode slug present: ") + slug);
        }
        logf("[tier0] install: %lld ms\n", r.ms);
    }

    // ---- doctor --json in the prepared sandbox ----------------------------
    {
        const std::filesystem::path ws = td.sub("ws");
        vztest::write_text(ws / ".zoo" / "config.json",
                           R"({"version":2,"project":{"name":"tier0","root":"."},)"
                           R"("vibezoo":{"transport":"stdio","tools":[)"
                           R"("vz_code_graph","vz_refactor","vz_audit","vz_whiteboard",)"
                           R"("vz_inspect_file","vz_web"],"lang":"en"}})"
                           "\n");
        vztest::write_text(ws / ".roo" / "mcp.json", R"({"mcpServers":{}})" "\n");

        const vztest::RunResult r =
            vztest::run_exe(exe,
                            {L"doctor", L"--json", L"--workspace", ws.wstring()}, td.path(),
                            60000);
        VZ_CHECK_MSG(r.exit_code == 0,
                     "doctor exit 0 (got " + std::to_string(r.exit_code) + ")");
        json j = json::parse(r.out, nullptr, false);
        VZ_CHECK_MSG(!j.is_discarded(), "doctor --json parses");
        if (!j.is_discarded()) {
            VZ_CHECK_MSG(j.value("version", "") == VIBEZOO_VERSION,
                         "doctor version == " VIBEZOO_VERSION);
            VZ_CHECK_MSG(j.value("tool_count", 0) == 6, "doctor tool_count == 6");
            const json& checks = j["checks"];
            VZ_CHECK_MSG(checks.is_array() && checks.size() == 8, "doctor has 8 checks");
            bool any_fail = false;
            for (const auto& c : checks) {
                if (c.value("status", "") == "fail") {
                    any_fail = true;
                    logf("[tier0] FAIL check: %s: %s\n", c.value("id", "?").c_str(),
                         c.value("message", "?").c_str());
                }
            }
            VZ_CHECK_MSG(!any_fail, "no doctor check has status 'fail'");
            const std::string overall = j.value("overall", "");
            VZ_CHECK_MSG(overall == "healthy" || overall == "degraded",
                         "doctor overall healthy|degraded, got: " + overall);
        }
        logf("[tier0] doctor: %lld ms\n", r.ms);
    }

    // ---- uninstall --tools zoo-code --------------------------------------
    {
        json mcp = json::parse(vztest::read_text(settings), nullptr, false);
        mcp["mcpServers"]["foreign"] = {{"command", "keep-foreign"}};
        vztest::write_text(settings, mcp.dump(2));
        const std::filesystem::path modes = settings.parent_path() / "custom_modes.yaml";
        vztest::write_text(modes, vztest::read_text(modes) +
                                    "  - slug: foreign-mode\n    name: Foreign\n    roleDefinition: keep\n");
        const vztest::RunResult r =
            vztest::run_exe(exe,
                            {L"uninstall", L"--tools", L"zoo-code", L"--zoo-settings",
                             settings.wstring(), L"--json"}, td.path(), 30000);
        VZ_CHECK_MSG(r.exit_code == 0, "uninstall exit 0: " + r.err);
        const json report = json::parse(r.out, nullptr, false);
        VZ_CHECK_MSG(report.value("status", "") == "uninstalled", "uninstall status");
        const json after = json::parse(vztest::read_text(settings), nullptr, false);
        VZ_CHECK_MSG(!after["mcpServers"].contains("vibezoo") &&
                         after["mcpServers"].contains("foreign"),
                     "uninstall removes only vibezoo MCP entry");
        const std::string modes_after = vztest::read_text(modes);
        VZ_CHECK_MSG(modes_after.find("slug: foreign-mode") != std::string::npos &&
                         modes_after.find("slug: code") == std::string::npos,
                     "uninstall preserves foreign mode and removes VibeZoo modes");
        VZ_CHECK_MSG(std::filesystem::exists(bin_dir / "vibezoo.exe"),
                     "uninstall leaves binary in place");
        const vztest::RunResult again =
            vztest::run_exe(exe,
                            {L"uninstall", L"--tools", L"zoo-code", L"--zoo-settings",
                             settings.wstring(), L"--json"}, td.path(), 30000);
        VZ_CHECK_MSG(again.exit_code == 0, "second uninstall exit 0");
        const json second = json::parse(again.out, nullptr, false);
        VZ_CHECK_MSG(second.value("status", "") == "unchanged", "uninstall is idempotent");
    }

    return vztest::report("tier0_selftest");
}
