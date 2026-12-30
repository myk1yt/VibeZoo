// Tier 0 -- CLI surface: --version, list-tools, install, doctor (blueprint §10
// Gates 1-2 prerequisites). Everything runs against the real vibezoo binary
// in an isolated %TEMP% sandbox.
#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "harness.hpp"
#include "platform/platform.hpp"
#include "version.hpp"

namespace {

using vztest::json;
using vztest::logf;

#ifdef _WIN32
constexpr const char* kInstalledBinaryName = "vibezoo.exe";
#else
constexpr const char* kInstalledBinaryName = "vibezoo";
#endif

const char* const kExpectedNames[6] = {"vz_code_graph", "vz_refactor",       "vz_audit",
                                       "vz_whiteboard", "vz_inspect_file",   "vz_web"};
const char* const kExpectedActions[6] = {
    "outline,references,call_graph,dependencies,impact", "patch,rename_symbol",
    "file,diff", "draw,read,capture", "list_uploads,analyze", "search,fetch"};

// Minimal UTF-8 validator: rejects orphaned continuation bytes, overlong
// leading bytes (0xC0/0xC1/0xF5+), and truncated multibyte sequences.
bool valid_utf8(const std::string& s) {
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        int cont = 0;
        if (c >= 0xC2 && c <= 0xDF) {
            cont = 1;
        } else if (c >= 0xE0 && c <= 0xEF) {
            cont = 2;
        } else if (c >= 0xF0 && c <= 0xF4) {
            cont = 3;
        } else {
            return false;
        }
        if (i + static_cast<std::size_t>(cont) >= s.size()) return false;
        for (int k = 1; k <= cont; ++k) {
            if ((static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]) & 0xC0) != 0x80) {
                return false;
            }
        }
        i += static_cast<std::size_t>(cont) + 1;
    }
    return true;
}

bool has_non_ascii(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](char c) {
        return static_cast<unsigned char>(c) >= 0x80;
    });
}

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
        vztest::set_env(L"VIBEZOO_LANG", std::wstring(L"ko"));
        const vztest::RunResult r = vztest::run_exe(exe, {L"--help"}, td.path());
        vztest::set_env(L"VIBEZOO_LANG", std::nullopt);
        VZ_CHECK_MSG(r.exit_code == 0, "VIBEZOO_LANG=ko --help exit 0");
        int korean_phrases = 0;
        for (const char* phrase : {"사용법", "명령", "설치", "제거", "문서"}) {
            if (r.out.find(phrase) != std::string::npos) ++korean_phrases;
        }
        VZ_CHECK_MSG(korean_phrases >= 3, "VIBEZOO_LANG=ko --help has >= 3 Korean phrases");
        VZ_CHECK_MSG(r.out.find("Usage:") == std::string::npos,
                     "VIBEZOO_LANG=ko --help is localized");
    }
    // ---- i18n registry: every registered locale renders valid UTF-8 --------
    {
        // Extend this list as new catalogs land in the kRegistry. Each tag
        // must render the top-level help and the install page without
        // throwing, with structurally valid UTF-8 on stdout/stderr.
        const char* const kRegisteredTags[] = {
            "en", "ar", "bg", "cs", "de", "es", "fr", "he", "hu", "it",
            "ja", "ko", "pl", "pt-BR", "ru", "th", "tr", "vi", "zh-CN", "zh-TW"};
        for (const char* tag : kRegisteredTags) {
            const std::wstring wtag(tag, tag + std::char_traits<char>::length(tag));
            vztest::set_env(L"VIBEZOO_LANG", wtag);
            const vztest::RunResult main_help = vztest::run_exe(exe, {L"--help"}, td.path());
            const vztest::RunResult install_help =
                vztest::run_exe(exe, {L"install", L"--help"}, td.path());
            vztest::set_env(L"VIBEZOO_LANG", std::nullopt);
            VZ_CHECK_MSG(main_help.exit_code == 0 && main_help.err.empty(),
                         std::string("VIBEZOO_LANG=") + tag + " --help exit 0, clean stderr");
            VZ_CHECK_MSG(!main_help.out.empty(),
                         std::string("VIBEZOO_LANG=") + tag + " --help writes stdout");
            VZ_CHECK_MSG(install_help.exit_code == 0 && install_help.err.empty(),
                         std::string("VIBEZOO_LANG=") + tag + " install --help exit 0");
            VZ_CHECK_MSG(valid_utf8(main_help.out) && valid_utf8(main_help.err),
                         std::string("VIBEZOO_LANG=") + tag + " --help is valid UTF-8");
            VZ_CHECK_MSG(valid_utf8(install_help.out) && valid_utf8(install_help.err),
                         std::string("VIBEZOO_LANG=") + tag + " install --help is valid UTF-8");
            if (std::string(tag) != "en") {
                VZ_CHECK_MSG(has_non_ascii(main_help.out),
                             std::string("VIBEZOO_LANG=") + tag + " --help is localized");
            }
        }
    }
    // ---- i18n fallback: unknown tag renders byte-identical to en -----------
    {
        vztest::set_env(L"VIBEZOO_LANG", std::wstring(L"en"));
        const vztest::RunResult en_main = vztest::run_exe(exe, {L"--help"}, td.path());
        const vztest::RunResult en_install =
            vztest::run_exe(exe, {L"install", L"--help"}, td.path());
        vztest::set_env(L"VIBEZOO_LANG", std::wstring(L"xx-Unknown"));
        const vztest::RunResult xx_main = vztest::run_exe(exe, {L"--help"}, td.path());
        const vztest::RunResult xx_install =
            vztest::run_exe(exe, {L"install", L"--help"}, td.path());
        vztest::set_env(L"VIBEZOO_LANG", std::nullopt);
        VZ_CHECK_MSG(xx_main.exit_code == 0 && xx_install.exit_code == 0,
                     "VIBEZOO_LANG=xx-Unknown renders help exit 0");
        VZ_CHECK_MSG(xx_main.out == en_main.out,
                     "VIBEZOO_LANG=xx-Unknown --help is byte-identical to en");
        VZ_CHECK_MSG(xx_install.out == en_install.out,
                     "VIBEZOO_LANG=xx-Unknown install --help is byte-identical to en");
    }
    // ---- i18n resolution: case/region variants select Korean ---------------
    {
        vztest::set_env(L"VIBEZOO_LANG", std::wstring(L"en"));
        const vztest::RunResult en_main = vztest::run_exe(exe, {L"--help"}, td.path());
        for (const wchar_t* variant : {L"KO", L"ko-KR"}) {
            vztest::set_env(L"VIBEZOO_LANG", std::wstring(variant));
            const vztest::RunResult r = vztest::run_exe(exe, {L"--help"}, td.path());
            vztest::set_env(L"VIBEZOO_LANG", std::nullopt);
            VZ_CHECK_MSG(r.exit_code == 0 && r.err.empty(),
                         "VIBEZOO_LANG variant --help exit 0, clean stderr");
            VZ_CHECK_MSG(r.out != en_main.out,
                         "VIBEZOO_LANG variant --help differs from en");
            VZ_CHECK_MSG(has_non_ascii(r.out), "VIBEZOO_LANG variant --help contains non-ASCII");
        }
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
        VZ_CHECK_MSG(std::filesystem::exists(bin_dir / kInstalledBinaryName),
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
                // FIX-001: fresh installs auto-approve ONLY the read-only
                // vz_code_graph tool.
                const json& allow = entry["alwaysAllow"];
                VZ_CHECK_MSG(allow.is_array() && allow.size() == 1 &&
                                 allow[0].is_string() &&
                                 allow[0].get<std::string>() == "vz_code_graph",
                             "fresh install alwaysAllow == [\"vz_code_graph\"]");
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
            VZ_CHECK_MSG(checks.is_array() && checks.size() == 9, "doctor has 9 checks");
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
        VZ_CHECK_MSG(std::filesystem::exists(bin_dir / kInstalledBinaryName),
                     "uninstall leaves binary in place");
        const vztest::RunResult again =
            vztest::run_exe(exe,
                            {L"uninstall", L"--tools", L"zoo-code", L"--zoo-settings",
                             settings.wstring(), L"--json"}, td.path(), 30000);
        VZ_CHECK_MSG(again.exit_code == 0, "second uninstall exit 0");
        const json second = json::parse(again.out, nullptr, false);
        VZ_CHECK_MSG(second.value("status", "") == "unchanged", "uninstall is idempotent");
    }

    // ---- N12: --lang override + --version/serve-stdio arg rejection -------
    {
        const vztest::RunResult help_ko =
            vztest::run_exe(exe, {L"--help", L"--lang", L"ko"}, td.path());
        VZ_CHECK_MSG(help_ko.exit_code == 0, "N12 --help --lang ko exit 0");
        VZ_CHECK_MSG(help_ko.out.find("사용법") != std::string::npos,
                     "N12 --help --lang ko renders Korean");
        const vztest::RunResult lang_eq =
            vztest::run_exe(exe, {L"--help", L"--lang=ko"}, td.path());
        VZ_CHECK_MSG(lang_eq.exit_code == 0 && lang_eq.out.find("사용법") != std::string::npos,
                     "N12 --lang=ko form works");
        const vztest::RunResult doctor_ko =
            vztest::run_exe(exe, {L"doctor", L"--lang", L"ko"}, td.path());
        VZ_CHECK_MSG(doctor_ko.exit_code == 0,
                     "N12 doctor --lang ko exit 0 (got " +
                         std::to_string(doctor_ko.exit_code) + "): " + doctor_ko.err);
        VZ_CHECK_MSG(doctor_ko.err.find("unknown argument") == std::string::npos,
                     "N12 --lang stripped before doctor parsing");
        VZ_CHECK_MSG(doctor_ko.out.find("전체 상태") != std::string::npos,
                     "N12 doctor --lang ko renders Korean header");
        const vztest::RunResult bad_after_version =
            vztest::run_exe(exe, {L"--version", L"--bogus"}, td.path());
        VZ_CHECK_MSG(bad_after_version.exit_code == 2,
                     "N12 unknown arg after --version exits 2");
        const vztest::RunResult bad_after_stdio =
            vztest::run_exe(exe, {L"serve-stdio", L"--bogus"}, td.path());
        VZ_CHECK_MSG(bad_after_stdio.exit_code == 2,
                     "N12 unknown arg after serve-stdio exits 2");
        const vztest::RunResult version_json =
            vztest::run_exe(exe, {L"--version", L"--json"}, td.path());
        const json vj = json::parse(version_json.out, nullptr, false);
        VZ_CHECK_MSG(version_json.exit_code == 0 && !vj.is_discarded() &&
                         vj.value("toolCount", 0) == 6,
                     "N12 --version --json toolCount from kToolCount");
    }

    // ---- N12: VIBEZOO_DEBUG=1 JSONL logger writes no stdout/stderr ---------
    {
        const std::filesystem::path dbg_home = td.sub("debug_home");
        vztest::EnvOverrides env = {
            {L"VIBEZOO_HOME", dbg_home.wstring()},
            {L"VIBEZOO_DEBUG", L"1"},
        };
        std::string spawn_error;
        auto session = vztest::ChildSession::spawn(exe, {L"serve-stdio"}, td.path(), env,
                                                   &spawn_error);
        VZ_CHECK_MSG(session != nullptr, "N12 spawn debug serve-stdio: " + spawn_error);
        if (session) {
            std::string init_error;
            VZ_CHECK_MSG(vztest::do_initialize(*session, 1, &init_error),
                         "N12 debug session initialize");
            const vztest::RpcReply tools = vztest::rpc_roundtrip(
                *session, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"},
                           {"params", json::object()}});
            VZ_CHECK_MSG(tools.ok, "N12 debug session tools/list reply");
            session->close_stdin();
            long long code = -1;
            VZ_CHECK_MSG(session->wait_exit(5000, &code) && code == 0,
                         "N12 debug session exits 0");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            VZ_CHECK_MSG(session->stderr_text().empty(),
                         "N12 VIBEZOO_DEBUG writes 0 stderr pollution");
            const auto log_text =
                vibezoo::platform::read_file_text(dbg_home / "logs" / "mcp.jsonl", 1024 * 1024);
            VZ_CHECK_MSG(log_text.has_value(), "N12 debug log file written");
            if (log_text) {
                int lines = 0;
                std::size_t start = 0;
                bool all_valid = true;
                while (start < log_text->size()) {
                    const std::size_t nl = log_text->find('\n', start);
                    const std::string line = log_text->substr(
                        start, nl == std::string::npos ? std::string::npos : nl - start);
                    if (!line.empty()) {
                        ++lines;
                        if (json::parse(line, nullptr, false).is_discarded()) all_valid = false;
                    }
                    if (nl == std::string::npos) break;
                    start = nl + 1;
                }
                VZ_CHECK_MSG(lines >= 2 && all_valid,
                             "N12 debug log has >= 2 valid JSONL lines (got " +
                                 std::to_string(lines) + ")");
            }
        }
    }

    return vztest::report("tier0_selftest");
}
