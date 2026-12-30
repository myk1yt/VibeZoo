// unit_all -- white-box unit suites (blueprint §2.1 unit_*.cpp, folded into
// one executable; ctest registers each suite as its own test via argv[1]).
//
// Suites: platform error_registry ast code_graph refactor audit whiteboard
//         ssa html_markdown http_ssrf installer doctor doc_extractor
#include <algorithm>
#include <atomic>
#include <chrono>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <psapi.h>
#else
#include <arpa/inet.h>
#endif

#include "ast/ast_engine.hpp"
#include "cli/doctor.hpp"
#include "harness.hpp"
#include "install/installer.hpp"
#include "install/modes_yaml.hpp"
#include "mcp/mcp_stdio.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/crypto_hash.hpp"
#include "platform/debug_log.hpp"
#include "platform/i18n.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "settings.hpp"
#include "ast/workspace_walker.hpp"
#include "storage/error_registry.hpp"
#include "storage/ipc_state.hpp"
#include "tools/tool_audit.hpp"
#include "tools/tool_common.hpp"
#include "tools/tool_code_graph.hpp"
#include "tools/tool_refactor.hpp"
#include "tools/tool_web.hpp"
#include "tools/tool_whiteboard.hpp"
#include "version.hpp"
#include "vision/doc_extractor.hpp"
#include "vision/ssa_engine.hpp"
#include "web/html_markdown.hpp"
#include "web/http_client.hpp"
#include "wave3b_engine_impl.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4668)
#endif
#include "miniz/miniz.h"
#include "stb/stb_image_write.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// Declared in stb_image_write.h only inside the implementation section;
// the implementation is compiled into vibezoo_stb (stb_impl.cpp).
extern "C" unsigned char* stbi_write_png_to_mem(const unsigned char* pixels,
                                                ptrdiff_t stride_bytes, int x, int y, int n,
                                                int* out_len);

#include "tools/tool_inspect_file.hpp"
#include "vision/ocr_engine.hpp"

namespace vibezoo::tools {
// Internal helper (tool_inspect_file.cpp) exposed for FIX-058 regression tests.
std::string resolve_ocr_lang(const std::string& requested, const std::filesystem::path& file);
}  // namespace vibezoo::tools

namespace {

using vztest::json;
using vztest::logf;
using vibezoo::mcp::ServerContext;
using vibezoo::mcp::ToolResult;

std::string u8(std::string_view s) { return std::string(s); }

struct ChildToolResult {
    bool spawned = false;
    bool is_error = false;
    std::string text;
    std::string stderr_text;
};

ChildToolResult call_tool_with_home(const std::filesystem::path& home,
                                    const std::filesystem::path& workspace,
                                    std::string_view tool, const json& args) {
    ChildToolResult out;
    std::string error;
    vztest::EnvOverrides env = {{L"VIBEZOO_HOME", home.wstring()}};
    auto session = vztest::ChildSession::spawn(vztest::exe_path(), {L"serve-stdio"}, workspace,
                                               env, &error);
    if (!session) {
        out.text = error;
        return out;
    }
    out.spawned = true;
    std::string init_error;
    if (!vztest::do_initialize(*session, 1, &init_error)) {
        out.text = init_error;
        out.is_error = true;
    } else {
        const auto reply = vztest::tool_call(*session, 2, tool, args);
        out.text = vztest::result_text(reply);
        out.is_error = vztest::result_is_error(reply);
    }
    session->close_stdin();
    long long code = -1;
    session->wait_exit(5000, &code);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    out.stderr_text = session->stderr_text();
    return out;
}

// ---------------------------------------------------------------------------
// platform: atomic write + read-back, UTF-8 Korean path round-trip
// ---------------------------------------------------------------------------
// Recursively require a non-empty string description on every schema node that
// declares a type (covers nested edits[].items properties too).
void check_schema_descriptions(const vibezoo::mcp::json& props, const std::string& prefix) {
    for (const auto& [key, value] : props.items()) {
        if (!value.is_object()) continue;
        if (value.contains("type") || value.contains("properties")) {
            VZ_CHECK_MSG(value.value("description", "").size() > 0,
                         prefix + key + " has a non-empty string description");
        }
        if (value.contains("properties")) {
            check_schema_descriptions(value["properties"], prefix + key + ".");
        }
        if (value.contains("items") && value["items"].is_object() &&
            value["items"].contains("properties")) {
            check_schema_descriptions(value["items"]["properties"], prefix + key + "[].");
        }
    }
}

void suite_platform(const std::filesystem::path& root) {
    const std::filesystem::path dir = root / "platform";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    // Every frozen tool schema must be valid minified JSON and carry a
    // description on each parameter (host UIs render them as help text).
    {
        for (const auto& def : vibezoo::mcp::kToolDefinitions) {
            const auto parsed = vibezoo::mcp::json::parse(def.input_schema, nullptr, false);
            if (parsed.is_discarded()) {
                VZ_CHECK_MSG(false, std::string(def.name) + " input_schema is valid JSON");
                continue;
            }
            VZ_CHECK_MSG(parsed.value("type", "") == "object" &&
                             parsed.contains("properties") && parsed.contains("required"),
                         std::string(def.name) + " schema has object/properties/required");
            check_schema_descriptions(parsed["properties"], std::string(def.name) + ".");
        }
    }

    const std::filesystem::path settings_dir = dir / "settings";
    std::filesystem::create_directories(settings_dir, ec);
    {
        const auto missing = vibezoo::settings::load_from_file(settings_dir / "missing-config.json");
        VZ_CHECK_MSG(missing.web.engines.size() == 2 &&
                         missing.web.engines[0].name == "exa" &&
                         missing.web.engines[1].name == "ddg",
                     "missing config keeps built-in exa/ddg defaults");
        VZ_CHECK_MSG(missing.audit.entropy_threshold == 4.5 &&
                         missing.refactor.fuzzy_threshold == 0.85,
                     "missing config keeps scalar defaults");
    }
    {
        const auto path = settings_dir / "partial-config.json";
        vztest::write_text(path,
                           R"({"audit":{"entropy_threshold":5.25},)"
                           R"("inspect":{"ocr_lang_default":"kor"}})");
        const auto partial = vibezoo::settings::load_from_file(path);
        VZ_CHECK_MSG(partial.audit.entropy_threshold == 5.25 &&
                         partial.inspect.ocr_lang_default == "kor",
                     "partial config applies supplied fields");
        VZ_CHECK_MSG(partial.web.engines.size() == 2 &&
                         partial.code_graph.max_file_bytes == 1024 * 1024,
                     "partial config keeps defaults elsewhere");
    }
    {
        const auto path = settings_dir / "wrong-types-config.json";
        vztest::write_text(path,
                           R"({"web":{"fallback_on_empty":"yes","fetch":)"
                           R"({"max_redirects":"bad","timeout_ms":999999}},)"
                           R"("audit":{"entropy_threshold":"x","oversized_function_lines":10,)"
                           R"("god_class_methods":1000},"code_graph":{"max_file_bytes":1},)"
                           R"("refactor":{"fuzzy_threshold":2}})");
        const auto wrong = vibezoo::settings::load_from_file(path);
        VZ_CHECK_MSG(wrong.web.fallback_on_empty && wrong.web.max_redirects == 5 &&
                         wrong.web.timeout_ms == 60000,
                     "wrong web types fall back per key and numeric values clamp");
        VZ_CHECK_MSG(wrong.audit.entropy_threshold == 4.5 &&
                         wrong.audit.oversized_function_lines == 20 &&
                         wrong.audit.god_class_methods == 100,
                     "audit wrong types fall back and bounds clamp");
        VZ_CHECK_MSG(wrong.code_graph.max_file_bytes == 64 * 1024 &&
                         wrong.refactor.fuzzy_threshold == 0.99,
                     "code_graph/refactor bounds clamp");
    }
    {
        const auto path = settings_dir / "garbage-config.json";
        vztest::write_text(path, "{not json");
        const auto garbage = vibezoo::settings::load_from_file(path);
        VZ_CHECK_MSG(garbage.web.engines.size() == 2 &&
                         garbage.audit.entropy_threshold == 4.5,
                     "garbage JSON silently falls back to defaults");
    }
    {
        const auto path = settings_dir / "engines-config.json";
        vztest::write_text(path,
                           R"({"web":{"engines":[)"
                           R"({"name":"mysearch","type":"json_api","method":"POST",)"
                           R"("url":"https://my.example.com/search","results_path":"data.items",)"
                           R"("title_path":"title","link_path":"url","snippet_path":"description"},)"
                           R"({"name":"DDG","type":"html_scrape",)"
                           R"("url":"https://override.example.com/?q={query}"}]}})");
        const auto configured = vibezoo::settings::load_from_file(path);
        VZ_CHECK_MSG(configured.web.engines.size() == 3 &&
                         configured.web.engines[0].name == "exa" &&
                         configured.web.engines[1].name == "ddg" &&
                         configured.web.engines[2].name == "mysearch",
                     "user engine appends and built-ins retain order");
        VZ_CHECK_MSG(configured.web.engines[1].url ==
                         "https://override.example.com/?q={query}" &&
                         configured.web.engines[1].result_selector == ".result",
                     "same-name engine overrides supplied fields and keeps per-key defaults");
        VZ_CHECK_MSG(configured.web.search_order.size() == 3 &&
                         configured.web.search_order.back() == "mysearch",
                     "default search order includes appended engines");
    }

    // ---- N12: FIX-068 validation allowlist, builtin merge, hot reload -----
    {
        const json bad_root = json::parse(R"({"refactr":{}})");
        const auto bad_root_result = vibezoo::settings::validate_document(bad_root);
        VZ_CHECK_MSG(!bad_root_result.valid, "N12 unknown root key rejects config");
        bool named = false;
        for (const auto& e : bad_root_result.errors) {
            if (e.find("unknown key 'refactr'") != std::string::npos) named = true;
        }
        VZ_CHECK_MSG(named, "N12 unknown key error names the key");

        const json ddg_override =
            json::parse(R"({"web":{"engines":[{"name":"ddg","url":"https://html.duckduckgo.com/html/"}]}})");
        VZ_CHECK_MSG(vibezoo::settings::validate_document(ddg_override).valid,
                     "N12 partial builtin ddg override validates");

        const json bad_method =
            json::parse(R"({"web":{"engines":[{"name":"my","type":"json_api","method":"PUT",)"
                       R"("url":"https://example.com/x","results_path":"a","title_path":"b",)"
                       R"("link_path":"c"}]}})");
        const auto bad_method_result = vibezoo::settings::validate_document(bad_method);
        VZ_CHECK_MSG(!bad_method_result.valid, "N12 engine.method PUT rejected");
        bool method_named = false;
        for (const auto& e : bad_method_result.errors) {
            if (e.find("method must be GET or POST") != std::string::npos) method_named = true;
        }
        VZ_CHECK_MSG(method_named, "N12 method error explains GET/POST");

        const json json_api_no_snippet =
            json::parse(R"({"web":{"engines":[{"name":"my","type":"json_api","method":"POST",)"
                       R"("url":"https://example.com/x","results_path":"a","title_path":"b",)"
                       R"("link_path":"c"}]}})");
        VZ_CHECK_MSG(vibezoo::settings::validate_document(json_api_no_snippet).valid,
                     "N12 json_api snippet_path is optional");

        const json bad_accept = json::parse(R"({"web":{"accept_language":5}})");
        VZ_CHECK_MSG(!vibezoo::settings::validate_document(bad_accept).valid,
                     "N12 non-string web.accept_language rejected");

        const auto defaults = vibezoo::settings::default_settings();
        VZ_CHECK_MSG(defaults.web.accept_language == "en-US,en;q=0.9",
                     "N12 default web.accept_language");

        const auto missing_validation =
            vibezoo::settings::validate_file(dir / "does_not_exist_config.json");
        VZ_CHECK_MSG(missing_validation.valid && !missing_validation.exists &&
                         missing_validation.errors.empty() &&
                         !missing_validation.warnings.empty() &&
                         missing_validation.warnings[0].find("config.json not found") !=
                             std::string::npos,
                     "N12 validate_file missing file is valid with warning");

        // Hot reload: config.json edits are picked up without restart; a
        // parse failure keeps the last valid settings.
        const std::filesystem::path cfg = vibezoo::platform::vibezoo_home() / "config.json";
        vztest::write_text(cfg, R"({"audit":{"entropy_threshold":5.2}})");
        const double first = vibezoo::settings::instance().audit.entropy_threshold;
        VZ_CHECK_MSG(first == 5.2, "N12 hot reload initial read (" + std::to_string(first) + ")");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        vztest::write_text(cfg, R"({"audit":{"entropy_threshold":5.7}})");
        const double second = vibezoo::settings::instance().audit.entropy_threshold;
        VZ_CHECK_MSG(second == 5.7, "N12 hot reload picks up edit (" + std::to_string(second) + ")");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        vztest::write_text(cfg, "{broken json");
        const double third = vibezoo::settings::instance().audit.entropy_threshold;
        VZ_CHECK_MSG(third == 5.7,
                     "N12 hot reload keeps last valid on parse failure (" +
                         std::to_string(third) + ")");
    }

    // ---- N12: FIX-086 debug_log JSONL + 5 MiB rotation ---------------------
    {
        const std::filesystem::path log_path = vibezoo::debug_log::log_path();
        std::error_code log_ec;
        std::filesystem::remove(log_path, log_ec);
        const std::filesystem::path rotated_path = vibezoo::platform::path_from_utf8(
            vibezoo::platform::path_to_utf8(log_path) + ".1");
        std::filesystem::remove(rotated_path, log_ec);
        vibezoo::debug_log::Entry entry;
        entry.method = "tools/call";
        entry.tool = "vz_code_graph";
        entry.action = "outline";
        entry.duration_ms = 12;
        entry.workspace_key = vibezoo::debug_log::workspace_key("C:/Work/Project");
        entry.is_error = true;
        entry.error_code = "tool_error";
        VZ_CHECK_MSG(vibezoo::debug_log::emit(entry), "N12 debug_log emit succeeds");
        const auto text = vibezoo::platform::read_file_text(log_path, 64 * 1024);
        VZ_CHECK_MSG(text.has_value(), "N12 debug_log file exists");
        if (text) {
            const json line = json::parse(*text, nullptr, false);
            VZ_CHECK_MSG(!line.is_discarded() && line.value("method", "") == "tools/call" &&
                             line.value("tool", "") == "vz_code_graph" &&
                             line.value("action", "") == "outline" &&
                             line.value("is_error", false) &&
                             line.value("error_code", "") == "tool_error" &&
                             line.contains("ts_ms") && line.contains("duration_ms") &&
                             line.contains("workspace_key"),
                         "N12 debug_log entry has the documented field set");
            VZ_CHECK_MSG(line.dump().find("Work/Project") == std::string::npos,
                         "N12 debug_log stores workspace key, not raw path");
        }
        // Rotation: an over-5-MiB file moves to mcp.jsonl.1 before append.
        vztest::write_text(log_path, std::string(5u * 1024u * 1024u + 16u, 'x'));
        VZ_CHECK_MSG(vibezoo::debug_log::emit(entry), "N12 debug_log emit after rotation");
        VZ_CHECK_MSG(std::filesystem::exists(rotated_path),
                     "N12 debug_log rotated mcp.jsonl.1 created");
        const auto after = vibezoo::platform::read_file_text(log_path, 64 * 1024);
        VZ_CHECK_MSG(after && after->size() < 4096 &&
                         !json::parse(*after, nullptr, false).is_discarded(),
                     "N12 debug_log new file holds only the fresh JSONL line");
    }

    const std::filesystem::path file = dir / "atomic.txt";
    VZ_CHECK(vibezoo::platform::atomic_write_text(file, "hello"));
    VZ_CHECK(vztest::read_text(file) == "hello");
    VZ_CHECK(vibezoo::platform::atomic_write_text(file, "hello v2"));
    VZ_CHECK(vztest::read_text(file) == "hello v2");

    const auto text = vibezoo::platform::read_file_text(file, 1024);
    VZ_CHECK(text && *text == "hello v2");
    VZ_CHECK(!vibezoo::platform::read_file_text(dir / "missing.txt", 1024).has_value());

    // No stray temp files after atomic writes.
    std::size_t files = 0;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->is_regular_file(ec)) ++files;
    }
    VZ_CHECK_MSG(files == 1, "atomic write leaves no temp files");

    // UTF-8 Korean directory + file round-trip.
    const std::filesystem::path kdir = dir / u8("유니코드_폴더");
    std::filesystem::create_directories(kdir, ec);
    const std::filesystem::path kfile = kdir / u8("파일_테스트.txt");
    VZ_CHECK(vibezoo::platform::atomic_write_text(kfile, u8("한글 내용 저장")));
    const auto kread = vibezoo::platform::read_file_text(kfile, 1024);
    VZ_CHECK(kread && *kread == u8("한글 내용 저장"));

    // UTF-16 conversion round-trip.
    const std::string sample = u8("한글-Path/123.txt");
    VZ_CHECK(vibezoo::platform::utf16_to_utf8(vibezoo::platform::utf8_to_utf16(sample)) ==
             sample);

    const auto bytes = vibezoo::platform::read_file_bytes(file, 1024);
    VZ_CHECK(bytes && bytes->size() == std::string("hello v2").size());

    const auto canon = vibezoo::platform::canonical_or_lexical(file);
    VZ_CHECK(canon.is_absolute());

    // resolve_executable: PATH-only resolution returns an absolute path that
    // exists, and ProcessRunner rejects bare names fail-closed.
    const std::string git = vibezoo::platform::resolve_executable("git");
    if (!git.empty()) {
        VZ_CHECK_MSG(git.find(':') != std::string::npos || git.find('\\') == 0 ||
                         git.find('/') == 0,
                     "resolved git is absolute");
        std::error_code fec;
        VZ_CHECK_MSG(std::filesystem::exists(vibezoo::platform::path_from_utf8(git), fec),
                     "resolved git exists");
    }
    VZ_CHECK_MSG(vibezoo::platform::resolve_executable("definitely-not-a-real-tool-xyz").empty(),
                 "unknown bare name resolves to empty");
    bool bare_rejected = false;
    try {
        vibezoo::platform::ProcessSpec bare;
        bare.command = "git";
        bare.args = {"--version"};
        vibezoo::platform::ProcessRunner::run(bare);
    } catch (const std::exception&) {
        bare_rejected = true;
    }
    VZ_CHECK_MSG(bare_rejected, "ProcessRunner rejects bare command names");

    // confine_to_directory rejects trailing-space/dot filename components.
    bool dot_rejected = false;
    bool space_rejected = false;
    try {
        vibezoo::tools::confine_to_directory(dir, dir / "trailingdot.");
    } catch (const std::exception&) {
        dot_rejected = true;
    }
    try {
        vibezoo::tools::confine_to_directory(dir, dir / "trailing space ");
    } catch (const std::exception&) {
        space_rejected = true;
    }
    VZ_CHECK_MSG(dot_rejected, "confine rejects trailing-dot filename");
    VZ_CHECK_MSG(space_rejected, "confine rejects trailing-space filename");

    // Forbidden roots are rejected by CONTAINMENT: VIBEZOO_HOME itself and
    // anything inside it, ProgramFiles and anything inside it, SystemRoot.
    {
        bool vz_home_rejected = false;
        bool vz_sub_rejected = false;
        try {
            vibezoo::tools::resolve_workspace_root(
                std::optional<std::string>(vibezoo::platform::vibezoo_home().string()));
        } catch (const std::exception&) {
            vz_home_rejected = true;
        }
        try {
            const std::filesystem::path sub = vibezoo::platform::vibezoo_home() / "sub" / "deeper";
            vibezoo::tools::resolve_workspace_root(std::optional<std::string>(sub.string()));
        } catch (const std::exception&) {
            vz_sub_rejected = true;
        }
        VZ_CHECK_MSG(vz_home_rejected, "VIBEZOO_HOME itself is a forbidden root");
        VZ_CHECK_MSG(vz_sub_rejected, "a directory INSIDE VIBEZOO_HOME is a forbidden root");
        bool pf_rejected = false;
        if (const auto pf = vibezoo::platform::getenv_utf8("ProgramFiles"); pf && !pf->empty()) {
            try {
                vibezoo::tools::resolve_workspace_root(
                    std::optional<std::string>(*pf + "\\someChild"));
            } catch (const std::exception&) {
                pf_rejected = true;
            }
        } else {
            pf_rejected = true;  // env absent: nothing to test
        }
        VZ_CHECK_MSG(pf_rejected, "a directory inside ProgramFiles is a forbidden root");
    }

    // Grandchild inherits stdout and outlives the child: run() must return
    // promptly (it used to hang joining a reader thread blocked on EOF for as
    // long as the grandchild lived, ~30 s for the ping helper).
    {
        vibezoo::platform::ProcessSpec spec;
        spec.command = vibezoo::platform::path_to_utf8(
            std::filesystem::path(VIBEZOO_GRANDCHILD_SPAWNER_PATH));
        spec.timeout_ms = 3000;
        const auto start = std::chrono::steady_clock::now();
        const vibezoo::platform::ProcessResult res = vibezoo::platform::ProcessRunner::run(spec);
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
        VZ_CHECK_MSG(ms < 2500,
                     "run() returns promptly with a live grandchild holding stdout (took " +
                         std::to_string(ms) + " ms)");
        VZ_CHECK_MSG(res.exit_code == 0 && !res.timed_out,
                     "grandchild helper exited cleanly");
    }

    // ---- FIX-022 / FIX-024 regressions ------------------------------------
    {
        namespace fs = std::filesystem;
        const auto read_env_wide = [](const wchar_t* name) {
            return vztest::get_env(std::wstring(name));
        };
#ifdef _WIN32
        std::string cmd_exe = vibezoo::platform::resolve_executable("cmd");
        if (cmd_exe.empty()) cmd_exe = "C:\\Windows\\System32\\cmd.exe";
#endif

        // (a) Allowlist environment: secrets set in the parent never reach the
        // child; allowlisted vars and extra_env do.
        {
            const std::vector<std::wstring> secret_names = {
                L"EXA_API_KEY",    L"AWS_SECRET_ACCESS_KEY", L"GITHUB_TOKEN",
                L"OPENAI_API_KEY", L"ANTHROPIC_API_KEY",     L"VZ_CUSTOM_TOKEN",
                L"VZ_CUSTOM_SECRET", L"VZ_CUSTOM_KEY"};
            std::vector<std::pair<std::wstring, std::optional<std::wstring>>> saved;
            for (const auto& n : secret_names) {
                saved.emplace_back(n, read_env_wide(n.c_str()));
                vztest::set_env(n, std::wstring(L"secret_test"));
            }
            vibezoo::platform::ProcessSpec spec;
#ifdef _WIN32
            spec.command = cmd_exe;
            spec.args = {"/c", "set"};
#else
            // POSIX: /usr/bin/env prints the child's environment like cmd /c set.
            spec.command = vibezoo::platform::resolve_executable("env");
            spec.args = {};
#endif
            spec.timeout_ms = 10000;
            spec.extra_env = {{"VZ_EXTRA_PROBE", "extra_value"}};
            if (!spec.command.empty()) {
                const auto res = vibezoo::platform::ProcessRunner::run(spec);
                VZ_CHECK_MSG(!res.timed_out && res.exit_code == 0, "env probe child runs");
                std::string leaked;
                for (const auto& n : secret_names) {
                    const std::string needle = vibezoo::platform::utf16_to_utf8(n) + "=";
                    if (res.stdout_text.find(needle) != std::string::npos) leaked = needle;
                }
                VZ_CHECK_MSG(leaked.empty(),
                             "secret env vars are not inherited by children: " + leaked);
#ifdef _WIN32
                VZ_CHECK_MSG(res.stdout_text.find("SystemRoot=") != std::string::npos ||
                                 res.stdout_text.find("SYSTEMROOT=") != std::string::npos,
                             "allowlisted SystemRoot is present");
#endif
                VZ_CHECK_MSG(res.stdout_text.find("PATH=") != std::string::npos ||
                                 res.stdout_text.find("Path=") != std::string::npos,
                             "allowlisted PATH is present");
                VZ_CHECK_MSG(res.stdout_text.find("VZ_EXTRA_PROBE=extra_value") != std::string::npos,
                             "extra_env entries reach the child");
                vibezoo::platform::ProcessSpec inherit_spec = spec;
                inherit_spec.inherit_secrets = true;
                inherit_spec.extra_env.clear();
                const auto inherit_res = vibezoo::platform::ProcessRunner::run(inherit_spec);
                VZ_CHECK_MSG(
                    inherit_res.stdout_text.find("EXA_API_KEY=secret_test") != std::string::npos,
                    "inherit_secrets=true still passes the full parent env");
            } else {
                VZ_CHECK_MSG(false, "env probe command is resolvable");
            }
            for (const auto& [name, value] : saved) {
                vztest::set_env(name, value);
            }
        }

        // (b) 64 KiB stdin_data with an immediate-exit child and with a live
        // grandchild holding the stdin read end: run() must return bounded.
        {
            vibezoo::platform::ProcessSpec spec;
#ifdef _WIN32
            spec.command = cmd_exe;
            spec.args = {"/c", "exit", "0"};
#else
            spec.command = vibezoo::platform::resolve_executable("true");
            spec.args = {};
#endif
            if (!spec.command.empty()) {
                spec.stdin_data = std::string(64 * 1024, 'x');
                spec.timeout_ms = 5000;
                const auto start = std::chrono::steady_clock::now();
                const auto res = vibezoo::platform::ProcessRunner::run(spec);
                const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count();
                VZ_CHECK_MSG(!res.timed_out && res.exit_code == 0 && ms < 3000,
                             "64KiB stdin with an immediate-exit child returns without deadlock (" +
                                 std::to_string(ms) + " ms)");
            }
        }
        {
            vibezoo::platform::ProcessSpec spec;
            spec.command = vibezoo::platform::path_to_utf8(
                std::filesystem::path(VIBEZOO_GRANDCHILD_SPAWNER_PATH));
            spec.stdin_data = std::string(64 * 1024, 'y');
            spec.timeout_ms = 3000;
            const auto start = std::chrono::steady_clock::now();
            const auto res = vibezoo::platform::ProcessRunner::run(spec);
            const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
            VZ_CHECK_MSG(!res.timed_out && res.exit_code == 0 && ms < 2500,
                         "64KiB stdin with a live grandchild returns without deadlock (" +
                             std::to_string(ms) + " ms)");
        }
        {
            // A child that reads stdin to EOF must see EOF right after the
            // payload is flushed, not only when the child exits.
            vibezoo::platform::ProcessSpec spec;
#ifdef _WIN32
            spec.command = cmd_exe;
            spec.args = {"/c", "findstr /n .*"};
#else
            spec.command = vibezoo::platform::resolve_executable("cat");
            spec.args = {};
#endif
            if (!spec.command.empty()) {
                spec.stdin_data = std::string("alpha\nbeta\n");
                spec.timeout_ms = 5000;
                const auto res = vibezoo::platform::ProcessRunner::run(spec);
#ifdef _WIN32
                VZ_CHECK_MSG(!res.timed_out && res.exit_code == 0 &&
                                 res.stdout_text.find("1:alpha") != std::string::npos &&
                                 res.stdout_text.find("2:beta") != std::string::npos,
                             "stdin_data writer closes the pipe on completion (child sees EOF): " +
                                 res.stdout_text.substr(0, 120));
#else
                VZ_CHECK_MSG(!res.timed_out && res.exit_code == 0 &&
                                 res.stdout_text.find("alpha") != std::string::npos &&
                                 res.stdout_text.find("beta") != std::string::npos,
                             "stdin_data writer closes the pipe on completion (child sees EOF): " +
                                 res.stdout_text.substr(0, 120));
#endif
            }
        }

        // (c) Timeout kills the child AND its grandchild (Job Object assigned
        // before ResumeThread: cmd /c ping keeps a ping.exe grandchild alive).
#ifdef _WIN32
        {
            const int before = vztest::count_processes_named(L"ping.exe");
            vibezoo::platform::ProcessSpec spec;
            spec.command = cmd_exe;
            spec.args = {"/c", "ping -n 30 127.0.0.1"};
            spec.timeout_ms = 400;
            const auto res = vibezoo::platform::ProcessRunner::run(spec);
            VZ_CHECK_MSG(res.timed_out, "cmd /c ping times out");
            bool tree_dead = false;
            for (int attempt = 0; attempt < 30 && !tree_dead; ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                const int after = vztest::count_processes_named(L"ping.exe");
                if (before < 0 || after <= before) tree_dead = true;
            }
            VZ_CHECK_MSG(tree_dead, "timeout kills the whole child+grandchild tree");
        }
#else
        // Windows-only: cmd.exe/ping.exe job-object tree probe. POSIX keeps the
        // timeout assertion with /bin/sh spawning a `sleep 30` grandchild.
        {
            const std::string sh = vibezoo::platform::resolve_executable("sh");
            if (!sh.empty()) {
                vibezoo::platform::ProcessSpec spec;
                spec.command = sh;
                spec.args = {"-c", "sleep 30"};
                spec.timeout_ms = 400;
                const auto res = vibezoo::platform::ProcessRunner::run(spec);
                VZ_CHECK_MSG(res.timed_out, "sh -c 'sleep 30' times out");
            }
        }
#endif

        // (d) VIBEZOO_WORKSPACE_ROOT is the boundary for target_path.
        {
            const fs::path ws_root = dir / "env_ws_root";
            const fs::path cwd_sub = ws_root / "cwd_sub";
            const fs::path sibling = ws_root / "sibling";
            const fs::path outside = dir / "env_ws_outside";
            std::filesystem::create_directories(cwd_sub, ec);
            std::filesystem::create_directories(sibling, ec);
            std::filesystem::create_directories(outside, ec);
            vztest::write_text(sibling / "target.ts", "export const t = 1;\n");
            vztest::write_text(outside / "escape.ts", "export const e = 1;\n");
            const auto saved_root = read_env_wide(L"VIBEZOO_WORKSPACE_ROOT");
            const fs::path saved_cwd = fs::current_path(ec);
            vztest::set_env(L"VIBEZOO_WORKSPACE_ROOT", ws_root.wstring());
            fs::current_path(cwd_sub, ec);
            bool sibling_ok = false;
            try {
                const fs::path r = vibezoo::tools::resolve_workspace_root(
                    std::optional<std::string>(vibezoo::platform::path_to_utf8(sibling / "target.ts")));
                sibling_ok = vibezoo::tools::path_is_within(sibling, r) &&
                             vibezoo::tools::path_is_within(r, sibling);
            } catch (const std::exception&) {
            }
            VZ_CHECK_MSG(sibling_ok,
                         "VIBEZOO_WORKSPACE_ROOT accepts target_path in a sibling dir of cwd");
            bool rel_ok = false;
            try {
                const fs::path r =
                    vibezoo::tools::resolve_workspace_root(std::optional<std::string>("sibling"));
                rel_ok = vibezoo::tools::path_is_within(sibling, r) &&
                         vibezoo::tools::path_is_within(r, sibling);
            } catch (const std::exception&) {
            }
            VZ_CHECK_MSG(rel_ok, "relative target_path resolves against VIBEZOO_WORKSPACE_ROOT");
            bool outside_rejected = false;
            try {
                vibezoo::tools::resolve_workspace_root(std::optional<std::string>(
                    vibezoo::platform::path_to_utf8(outside)));
            } catch (const std::exception&) {
                outside_rejected = true;
            }
            VZ_CHECK_MSG(outside_rejected, "target_path outside VIBEZOO_WORKSPACE_ROOT is rejected");
            vztest::set_env(L"VIBEZOO_WORKSPACE_ROOT", saved_root);
            std::error_code cwd_ec;
            fs::current_path(saved_cwd, cwd_ec);
        }

        // (e) confine_to_directory resolves relative candidates against root.
        {
            const fs::path sub_root = dir / "confine_sub";
            std::filesystem::create_directories(sub_root, ec);
            vztest::write_text(sub_root / "a.ts", "export const a = 1;\n");
            bool resolved_ok = false;
            try {
                const fs::path confined =
                    vibezoo::tools::confine_to_directory(sub_root, fs::path("a.ts"));
                resolved_ok =
                    vibezoo::tools::path_is_within(sub_root / "a.ts", confined) &&
                    vibezoo::tools::path_is_within(confined, sub_root / "a.ts");
            } catch (const std::exception&) {
            }
            VZ_CHECK_MSG(resolved_ok,
                         "confine_to_directory resolves relative candidate against root");
            bool new_ok = false;
            try {
                const fs::path confined =
                    vibezoo::tools::confine_to_directory(sub_root, fs::path("new.ts"));
                new_ok = vibezoo::tools::path_is_within(sub_root / "new.ts", confined) &&
                         vibezoo::tools::path_is_within(confined, sub_root / "new.ts");
            } catch (const std::exception&) {
            }
            VZ_CHECK_MSG(new_ok, "confine_to_directory resolves a new relative candidate");
            bool escape_rejected = false;
            try {
                (void)vibezoo::tools::confine_to_directory(sub_root, fs::path("../escape.ts"));
            } catch (const std::exception&) {
                escape_rejected = true;
            }
            VZ_CHECK_MSG(escape_rejected, "relative ../ candidate escapes and is rejected");
        }

        // (f) Korean-named repo: git_repo_root + confine round-trip, and the
        // hardened git spec injects the -c flags / --no-textconv.
        {
            const std::string git_exe = vibezoo::platform::resolve_executable("git");
            if (git_exe.empty()) {
                vztest::logf("[unit] platform Korean git test skipped: git not on PATH\n");
            } else {
                const fs::path repo = dir / vibezoo::platform::path_from_utf8(u8("한글_저장소")) /
                                      vibezoo::platform::path_from_utf8(u8("작업공간"));
                const fs::path sub = repo / vibezoo::platform::path_from_utf8(u8("하위"));
                const fs::path korean_file = sub / vibezoo::platform::path_from_utf8(u8("파일.ts"));
                std::filesystem::create_directories(sub, ec);
                vztest::write_text(korean_file, "export const k = 1;\n");
                auto git_run = [&](const std::vector<std::wstring>& args) {
                    return vztest::run_exe(vibezoo::platform::path_from_utf8(git_exe), args, repo,
                                           60000)
                        .exit_code;
                };
                VZ_CHECK(git_run({L"init"}) == 0);
                std::string err;
                const fs::path detected = vibezoo::tools::git_repo_root(repo, err);
                VZ_CHECK_MSG(!detected.empty() &&
                                 vibezoo::tools::path_is_within(detected, repo) &&
                                 vibezoo::tools::path_is_within(repo, detected),
                             "git_repo_root round-trips a Korean path: " + err);
                const fs::path confined = vibezoo::tools::confine_to_directory(
                    repo, vibezoo::platform::path_from_utf8(u8("하위/파일.ts")));
                VZ_CHECK_MSG(vibezoo::tools::path_is_within(korean_file, confined) &&
                                 vibezoo::tools::path_is_within(confined, korean_file),
                             "confine_to_directory keeps Korean relative path intact: " +
                                 vibezoo::platform::path_to_utf8(confined));
                const auto diff_spec =
                    vibezoo::tools::make_hardened_git_spec(git_exe, repo, {"diff", "--name-status"});
#ifdef _WIN32
                const std::string hooks_null = "core.hooksPath=NUL";
#else
                const std::string hooks_null = "core.hooksPath=/dev/null";
#endif
                const bool flags_ok =
                    diff_spec.args.size() == 18 && diff_spec.args[0] == "-c" &&
                    diff_spec.args[1] == "core.fsmonitor=false" && diff_spec.args[2] == "-c" &&
                    diff_spec.args[3] == hooks_null && diff_spec.args[4] == "-c" &&
                    diff_spec.args[5] == "protocol.ext.allow=never" &&
                    diff_spec.args[6] == "-c" && diff_spec.args[7] == "credential.helper=" &&
                    diff_spec.args[8] == "-c" && diff_spec.args[9] == "core.sshCommand=false" &&
                    diff_spec.args[10] == "-c" && diff_spec.args[11] == "diff.external=" &&
                    diff_spec.args[12] == "-c" && diff_spec.args[13] == "core.pager=cat" &&
                    diff_spec.args[14] == "diff" && diff_spec.args[15] == "--no-textconv" &&
                    diff_spec.args[16] == "--no-ext-diff" &&
                    diff_spec.args[17] == "--name-status";
                VZ_CHECK_MSG(flags_ok, "make_hardened_git_spec injects hardened -c flags, --no-textconv, and --no-ext-diff");
                const auto diff_res = vibezoo::platform::ProcessRunner::run(diff_spec);
                VZ_CHECK_MSG(!diff_res.timed_out && diff_res.exit_code == 0,
                             "hardened git diff runs cleanly: " + diff_res.stderr_text.substr(0, 200));
                // A repo-configured fsmonitor helper must never execute.
                VZ_CHECK(git_run({L"config", L"core.fsmonitor",
                                  std::filesystem::path(VIBEZOO_PLANTED_TOOL_PATH).wstring()}) == 0);
                auto status_spec =
                    vibezoo::tools::make_hardened_git_spec(git_exe, repo, {"status", "--porcelain"});
                (void)vibezoo::platform::ProcessRunner::run(status_spec);
                VZ_CHECK_MSG(!std::filesystem::exists(repo / "PLANTED_MARKER.txt", ec),
                             "core.fsmonitor override prevents repo-config helper execution");
            }
        }
    }

    // FIX-023: path_for_io normalizes separators and applies \\?\ correctly.
#ifdef _WIN32
    {
        using vibezoo::platform::path_for_io;
        const std::filesystem::path unc =
            path_for_io(std::filesystem::path(L"\\\\server\\share\\dir\\file.txt"));
        VZ_CHECK_MSG(unc.native().rfind(L"\\\\?\\UNC\\server\\share\\dir\\file.txt", 0) == 0,
                     "path_for_io maps UNC to \\\\?\\UNC\\: " +
                         vibezoo::platform::path_to_utf8(unc));
        std::wstring long_path = L"C:\\";
        for (int i = 0; i < 30; ++i) long_path += L"segment_0123456789\\";
        long_path += L"file.txt";
        const std::filesystem::path long_io = path_for_io(std::filesystem::path(long_path));
        VZ_CHECK_MSG(long_io.native().rfind(L"\\\\?\\C:\\", 0) == 0 &&
                         long_io.native().size() > 260,
                     "path_for_io prefixes >=240-char drive paths with \\\\?\\: " +
                         vibezoo::platform::path_to_utf8(long_io).substr(0, 24));
        const std::filesystem::path mixed =
            path_for_io(std::filesystem::path(L"C:/foo//bar/../baz/qux.txt"));
        VZ_CHECK_MSG(mixed.native() == L"C:\\foo\\baz\\qux.txt",
                     "path_for_io normalizes mixed separators and ..: " +
                         vibezoo::platform::path_to_utf8(mixed));
        const std::filesystem::path prefixed =
            path_for_io(std::filesystem::path(L"\\\\?\\C:\\keep\\me.txt"));
        VZ_CHECK_MSG(prefixed.native() == L"\\\\?\\C:\\keep\\me.txt",
                     "path_for_io passes existing \\\\?\\ prefix through");
        const std::filesystem::path rel =
            path_for_io(std::filesystem::path(L"relative_dir/../file.txt"));
        VZ_CHECK_MSG(rel.is_absolute() && rel.native().find(L'/') == std::wstring::npos,
                     "path_for_io returns absolute backslash path for relative input: " +
                         vibezoo::platform::path_to_utf8(rel));
    }
#endif  // Windows-only: \\?\ long-path prefixing is Win32-only.

    // FIX-076: random_hex8 draws 32 bits (full hex alphabet), not hex-of-ASCII.
    {
        int counts[16] = {};
        std::vector<std::uint32_t> seen;
        seen.reserve(10000);
        bool well_formed = true;
        for (int i = 0; i < 10000 && well_formed; ++i) {
            const std::string h = vibezoo::crypto::random_hex8();
            if (h.size() != 8) {
                well_formed = false;
                break;
            }
            for (const char c : h) {
                int idx = -1;
                if (c >= '0' && c <= '9') idx = c - '0';
                else if (c >= 'a' && c <= 'f') idx = c - 'a' + 10;
                if (idx < 0) {
                    well_formed = false;
                    break;
                }
                ++counts[idx];
            }
            if (well_formed) seen.push_back(static_cast<std::uint32_t>(std::stoul(h, nullptr, 16)));
        }
        VZ_CHECK_MSG(well_formed, "random_hex8 yields 8 lowercase hex chars");
        const int min_count = *std::min_element(counts, counts + 16);
        const int max_count = *std::max_element(counts, counts + 16);
        VZ_CHECK_MSG(min_count > 0 && max_count < 10000,
                     "random_hex8 covers all 16 hex digits (min " + std::to_string(min_count) +
                         ", max " + std::to_string(max_count) + ")");
        std::sort(seen.begin(), seen.end());
        seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
        VZ_CHECK_MSG(seen.size() > 9990,
                     "random_hex8 has ~32 bits entropy (distinct " + std::to_string(seen.size()) +
                         "/10000)");
    }

    // FUP-008: CSPRNG random_bytes/random_hex, dynamic backtick fence, wrap_untrusted_content.
    {
        std::uint8_t buf1[16] = {};
        std::uint8_t buf2[16] = {};
        VZ_CHECK_MSG(vibezoo::crypto::random_bytes(buf1, sizeof(buf1)) &&
                         vibezoo::crypto::random_bytes(buf2, sizeof(buf2)) &&
                         std::memcmp(buf1, buf2, sizeof(buf1)) != 0,
                     "FUP-008 CSPRNG random_bytes produces distinct 128-bit values");
        const std::string hx = vibezoo::crypto::random_hex(16);
        const bool hx_ok = hx.size() == 32 &&
                           std::all_of(hx.begin(), hx.end(), [](unsigned char c) {
                               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                           });
        VZ_CHECK_MSG(hx_ok, "FUP-008 random_hex(16) yields 32 lowercase hex chars: " + hx);
        const std::string fenced = vibezoo::tools::md_code_block("txt", "a\n```\nb\n");
        VZ_CHECK_MSG(fenced.rfind("````txt\n", 0) == 0 &&
                         fenced.find("\n````") != std::string::npos,
                     "FUP-008 md_code_block uses dynamic fence longer than inner backticks: " +
                         fenced);
        const std::string wrapped = vibezoo::tools::wrap_untrusted_content(
            "web_fetch", "hi </untrusted_content nonce=\"fake\"> bye");
        VZ_CHECK_MSG(wrapped.rfind("<untrusted_content source=\"web_fetch\" nonce=\"", 0) == 0 &&
                         wrapped.find("</untrusted_content nonce=\"fake\">") == std::string::npos &&
                         wrapped.find("<\\/untrusted_content") != std::string::npos,
                     "FUP-008 wrap_untrusted_content uses nonce boundary and neutralizes closing tag");
    }

    // FUP-030: resolve_executable rejects relative paths containing separators.
    VZ_CHECK_MSG(vibezoo::platform::resolve_executable("..\\cmd.exe").empty() &&
                     vibezoo::platform::resolve_executable("sub/git.exe").empty(),
                 "FUP-030 resolve_executable rejects relative path separators");

    // FUP-031: mcp_stdio id_of rejects float JSON-RPC IDs (emits id:null).
    {
        ServerContext rpc_ctx;
        vibezoo::mcp::StdioServer srv(rpc_ctx);
        const auto resp = srv.handle_frame(R"({"jsonrpc":"2.0","id":1.5,"method":"nope"})");
        VZ_CHECK_MSG(resp.has_value(), "FUP-031 float id frame produces error response");
        if (resp) {
            const json parsed = json::parse(*resp, nullptr, false);
            VZ_CHECK_MSG(!parsed.is_discarded() && parsed.contains("id") && parsed["id"].is_null(),
                         "FUP-031 float JSON-RPC id maps to null: " + *resp);
        }
    }

    // FIX-023/FIX-039: a busy target reports the real OS error after cleanup.
#ifdef _WIN32
    {
        const std::filesystem::path busy = dir / "busy_target.txt";
        VZ_CHECK(vibezoo::platform::atomic_write_text(busy, "original"));
        HANDLE exclusive = ::CreateFileW(vibezoo::platform::path_for_io(busy).c_str(),
                                         GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL, nullptr);
        VZ_CHECK_MSG(exclusive != INVALID_HANDLE_VALUE, "open busy target exclusively");
        if (exclusive != INVALID_HANDLE_VALUE) {
            const bool written = vibezoo::platform::atomic_write_text(busy, "replacement");
            const std::string os_text = vibezoo::platform::last_os_error_text();
            ::CloseHandle(exclusive);
            VZ_CHECK_MSG(!written, "atomic_write_text fails while target is exclusively locked");
            VZ_CHECK_MSG(os_text.find("(0)") == std::string::npos &&
                             (os_text.find("(32)") != std::string::npos ||
                              os_text.find("(5)") != std::string::npos ||
                              os_text.find("(33)") != std::string::npos),
                         "last_os_error_text reports the real rename error: " + os_text);
        }
        VZ_CHECK_MSG(vztest::read_text(busy) == "original",
                     "locked target content unchanged");
        VZ_CHECK_MSG(vibezoo::platform::atomic_write_text(busy, "replacement"),
                     "write succeeds once the lock is released");
    }
#endif  // Windows-only: Win32 exclusive-share lock + ERROR_SHARING_VIOLATION text.

    // FIX-076: read_file_bytes shares delete so an atomic rename of the file
    // being read succeeds (OneDrive-style replace via rename). MoveFileExW
    // REPLACE_EXISTING is rejected for any open destination, so exercise the
    // rename itself.
    {
        const std::filesystem::path race = dir / "read_race.txt";
        const std::filesystem::path alt = dir / "read_race.alt";
        VZ_CHECK(vibezoo::platform::atomic_write_text(race, "payload"));
        std::atomic<bool> stop{false};
        std::atomic<int> reads{0};
        std::thread reader([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                if (vibezoo::platform::read_file_bytes(race, 1024)) ++reads;
            }
        });
        int rename_failures = 0;
#ifdef _WIN32
        DWORD first_err = 0;
        for (int i = 0; i < 300; ++i) {
            if (::MoveFileExW(race.c_str(), alt.c_str(), 0) == 0) {
                if (first_err == 0) first_err = ::GetLastError();
                ++rename_failures;
            }
            if (::MoveFileExW(alt.c_str(), race.c_str(), 0) == 0) {
                if (first_err == 0) first_err = ::GetLastError();
                ++rename_failures;
            }
        }
#else
        unsigned long first_err = 0;
        std::error_code rename_ec;
        for (int i = 0; i < 300; ++i) {
            std::filesystem::rename(race, alt, rename_ec);
            if (rename_ec) {
                ++rename_failures;
                rename_ec.clear();
            }
            std::filesystem::rename(alt, race, rename_ec);
            if (rename_ec) {
                ++rename_failures;
                rename_ec.clear();
            }
        }
#endif
        stop.store(true);
        reader.join();
        VZ_CHECK_MSG(rename_failures == 0,
                     "read_file_bytes shares delete so concurrent rename succeeds (" +
                         std::to_string(rename_failures) + " failures, err " +
                         std::to_string(first_err) + ")");
        VZ_CHECK_MSG(reads.load() > 0, "concurrent reader completed reads");
    }
}

// ---------------------------------------------------------------------------
// error_registry: guard records, cap 100 newest-first, mark_auto_fix
// ---------------------------------------------------------------------------
void suite_error_registry(const std::filesystem::path& root) {
    (void)root;
    auto& reg = vibezoo::storage::ErrorRegistry::instance();
    VZ_CHECK_MSG(reg.registry_path().string().find("vibezoo_native_tests") != std::string::npos,
                 "registry lives inside the %TEMP% sandbox");

    std::vector<std::string> ids;
    ids.reserve(105);
    for (int i = 0; i < 105; ++i) {
        nlohmann::ordered_json args;
        args["i"] = i;
        ids.push_back(reg.record("vz_unit", args, "TestError", "boom", "unit.cpp:1"));
    }

    const std::string raw = vztest::read_text(reg.registry_path());
    json entries = json::parse(raw, nullptr, false);
    VZ_CHECK_MSG(!entries.is_discarded() && entries.is_array(), "registry parses as array");
    if (!entries.is_discarded() && entries.is_array()) {
        VZ_CHECK_MSG(entries.size() == 100, "registry capped at 100 entries");
        VZ_CHECK_MSG(entries[0]["id"] == ids.back(), "newest entry first");
        const std::string oldest = ids.front();
        const bool has_oldest =
            std::any_of(entries.begin(), entries.end(), [&](const json& e) {
                return e.value("id", "") == oldest;
            });
        VZ_CHECK_MSG(!has_oldest, "entry #1 evicted past the cap");
        VZ_CHECK_MSG(entries[0]["timestamp"].get<long long>() >=
                         entries[entries.size() - 1]["timestamp"].get<long long>(),
                     "timestamps non-increasing (newest-first)");
    }

    VZ_CHECK_MSG(reg.mark_auto_fix(ids.back(), true), "mark_auto_fix known id");
    VZ_CHECK_MSG(!reg.mark_auto_fix("ffffffff", true), "mark_auto_fix unknown id rejected");
    const json after = json::parse(vztest::read_text(reg.registry_path()), nullptr, false);
    if (!after.is_discarded() && after.is_array() && !after.empty()) {
        VZ_CHECK_MSG(after[0]["auto_fix_attempted"] == true, "auto_fix_attempted set");
        VZ_CHECK_MSG(after[0]["auto_fix_success"] == true, "auto_fix_success set");
    }

    const ToolResult guarded = vibezoo::storage::ErrorRegistry::instance().guard(
        "vz_guard", nlohmann::ordered_json::object(),
        []() -> ToolResult {
            throw std::runtime_error("guard-boom");
        });
    VZ_CHECK_MSG(guarded.is_error, "guard converts exception to isError result");
    VZ_CHECK_MSG(guarded.text.find("guard-boom") != std::string::npos,
                 "guard result carries message: " + guarded.text);
    const json guarded_reg =
        json::parse(vztest::read_text(reg.registry_path()), nullptr, false);
    if (!guarded_reg.is_discarded() && guarded_reg.is_array() && !guarded_reg.empty()) {
        VZ_CHECK_MSG(guarded_reg[0]["tool"] == "vz_guard", "guard recorded to registry");
        VZ_CHECK_MSG(guarded_reg.size() == 100, "registry still capped after guard");
    }

    // coerce_timestamp_ms: float seconds keep their fraction; ISO offsets are
    // applied; fractional digits are capped to the digits present.
    {
        using vibezoo::storage::ipc::coerce_timestamp_ms;
        const json float_seconds = 1700000000.5;
        VZ_CHECK_MSG(coerce_timestamp_ms(float_seconds) == 1700000000500LL,
                     "float epoch-seconds keep ms fraction (got " +
                         std::to_string(coerce_timestamp_ms(float_seconds)) + ")");
        const json iso_offset = std::string("2026-12-28T12:34:56+09:00");
        // 12:34:56+09:00 == 03:34:56Z
        const json iso_utc = std::string("2026-12-28T03:34:56Z");
        VZ_CHECK_MSG(coerce_timestamp_ms(iso_offset) == coerce_timestamp_ms(iso_utc),
                     "ISO +09:00 converted to UTC (got " +
                         std::to_string(coerce_timestamp_ms(iso_offset)) + " vs " +
                         std::to_string(coerce_timestamp_ms(iso_utc)) + ")");
        const json iso_frac_z = std::string("2026-12-28T03:34:56.5Z");
        VZ_CHECK_MSG(coerce_timestamp_ms(iso_frac_z) == coerce_timestamp_ms(iso_utc) + 500,
                     "fraction .5Z == 500 ms (got " +
                         std::to_string(coerce_timestamp_ms(iso_frac_z)) + ")");
        const json iso_frac_milli = std::string("2026-12-28T03:34:56.123Z");
        VZ_CHECK_MSG(coerce_timestamp_ms(iso_frac_milli) == coerce_timestamp_ms(iso_utc) + 123,
                     "fraction .123Z == 123 ms");
    }

    // Anonymization covers HOME and VIBEZOO_HOME, both slash forms and mixed
    // case on Windows (the recorded file_line is not anonymized when it has no
    // home prefix, so build a path that does).
    {
        const std::string home_upper_lower =
            vibezoo::platform::utf16_to_utf8(vibezoo::platform::home_dir().wstring());
#ifdef _WIN32
        std::string swapped = home_upper_lower;
        for (char& c : swapped) {
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        }
#else
        // Windows-only: mixed-case home-prefix anonymization; POSIX matches the
        // home prefix verbatim in both slash forms.
        std::string swapped = home_upper_lower;
#endif
        std::string forward = swapped;
        for (char& c : forward) {
            if (c == '\\') c = '/';
        }
        nlohmann::ordered_json args;
        args["p1"] = forward + "\\file.txt";
        args["p2"] = swapped + "/file.txt";
        const std::string id = reg.record("vz_anon", args, "E", "boom", forward + "\\x.cpp:1");
        (void)id;
        const json anon_entries = json::parse(vztest::read_text(reg.registry_path()), nullptr, false);
        if (!anon_entries.is_discarded() && anon_entries.is_array() && !anon_entries.empty()) {
            const json& top = anon_entries[0];
            const std::string p1 = top["parameters"].value("p1", "");
            const std::string p2 = top["parameters"].value("p2", "");
            VZ_CHECK_MSG(p1.rfind("~", 0) == 0, "forward-slash home prefix anonymized: " + p1);
            VZ_CHECK_MSG(p2.rfind("~", 0) == 0, "back-slash home prefix anonymized: " + p2);
            VZ_CHECK_MSG(top.value("file_line", "").rfind("~", 0) == 0,
                         "file_line home prefix anonymized (mixed case): " +
                             top.value("file_line", ""));
        }
    }

    // A registry larger than the 4 MiB read cap is rotated to .bak rather than
    // silently discarding history on the next write.
    {
        const auto reg_path = reg.registry_path();
        std::string big;
        big.reserve(4 * 1024 * 1024 + 64);
        big += "[{\"id\":\"x\",\"pad\":\"";
        big.append(4 * 1024 * 1024 + 1, 'a');
        big += "\"}]";
        std::error_code rot_ec;
        std::filesystem::remove(std::filesystem::path(reg_path.string() + ".bak"), rot_ec);
        vztest::write_text(reg_path, big);
        nlohmann::ordered_json args;
        args["i"] = 1;
        reg.record("vz_rot", args, "E", "m", "f:1");
        const auto bak = std::filesystem::path(reg_path.string() + ".bak");
        VZ_CHECK_MSG(std::filesystem::exists(bak, rot_ec),
                     "oversize registry rotated to registry.json.bak");
        const json fresh = json::parse(vztest::read_text(reg_path), nullptr, false);
        VZ_CHECK_MSG(!fresh.is_discarded() && fresh.is_array() && fresh.size() == 1 &&
                         fresh[0].value("tool", "") == "vz_rot",
                     "fresh registry holds the new entry after rotation");
    }

    // FIX-025: ToolResult-based errors are recorded via guard(); success is not.
    {
        const ToolResult failed = vibezoo::storage::ErrorRegistry::instance().guard(
            "vz_fake_tool", nlohmann::ordered_json::object(),
            []() -> ToolResult {
                ToolResult r;
                r.text = "simulated tool failure detail";
                r.is_error = true;
                return r;
            });
        VZ_CHECK_MSG(failed.is_error && failed.text == "simulated tool failure detail",
                     "guard passes the error ToolResult through unchanged");
        const json guarded_entries =
            json::parse(vztest::read_text(reg.registry_path()), nullptr, false);
        const std::size_t before = guarded_entries.is_array() ? guarded_entries.size() : 0;
        if (!guarded_entries.is_discarded() && guarded_entries.is_array() &&
            !guarded_entries.empty()) {
            VZ_CHECK_MSG(guarded_entries[0]["tool"] == "vz_fake_tool" &&
                             guarded_entries[0]["exception_type"] == "ToolErrorResult",
                         "guard records ToolResult is_error under ToolErrorResult");
            VZ_CHECK_MSG(guarded_entries[0].value("exception_message", "").find(
                             "simulated tool failure detail") != std::string::npos,
                         "recorded ToolResult message carries the tool error text");
        }
        const ToolResult ok = vibezoo::storage::ErrorRegistry::instance().guard(
            "vz_fake_tool", nlohmann::ordered_json::object(),
            []() -> ToolResult {
                ToolResult r;
                r.text = "fine";
                return r;
            });
        VZ_CHECK_MSG(!ok.is_error, "guard passes success through");
        const json after_ok = json::parse(vztest::read_text(reg.registry_path()), nullptr, false);
        VZ_CHECK_MSG(after_ok.is_array() && after_ok.size() == before,
                     "guard does not record successful results");
    }

    // FIX-025: sensitive arguments are redacted; url keeps scheme+host+path.
    {
        nlohmann::ordered_json args;
        args["diff"] = "*** Begin Patch secret diff body ***";
        args["edits"] =
            nlohmann::ordered_json::array({nlohmann::ordered_json{{"old", "secret_edit"}}});
        args["commands"] = nlohmann::ordered_json::array({"rm -rf /secret"});
        args["headers"] = nlohmann::ordered_json{{"Authorization", "Bearer topsecret"}};
        args["body"] = "private request body";
        args["api_key"] = "sk-live-12345";
        args["token"] = "tok-abc";
        args["password"] = "hunter2";
        args["secret"] = "shh";
        args["url"] = "https://user:pass@example.com:8443/path/to?q=secret_query&x=1#frag";
        args["nested"] =
            nlohmann::ordered_json{{"password", "nested-pw"}, {"keep", "visible"}};
        args["file_path"] = "C:/workspace/src/app.ts";
        reg.record("vz_redact", args, "E", "msg", "unit.cpp:2");
        const std::string redact_raw = vztest::read_text(reg.registry_path());
        const json redact_entries = json::parse(redact_raw, nullptr, false);
        if (!redact_entries.is_discarded() && redact_entries.is_array() &&
            !redact_entries.empty()) {
            const json& params = redact_entries[0]["parameters"];
            const auto redacted = [](const std::string& v) {
                return v.rfind("[redacted: ", 0) == 0 && v.size() > 12 &&
                       v.compare(v.size() - 7, 7, " bytes]") == 0;
            };
            VZ_CHECK_MSG(redacted(params.value("diff", "")),
                         "diff redacted: " + params.value("diff", ""));
            VZ_CHECK_MSG(redacted(params.value("edits", "")), "edits redacted");
            VZ_CHECK_MSG(redacted(params.value("commands", "")), "commands redacted");
            VZ_CHECK_MSG(redacted(params.value("headers", "")), "headers redacted");
            VZ_CHECK_MSG(redacted(params.value("body", "")), "body redacted");
            VZ_CHECK_MSG(redacted(params.value("api_key", "")), "api_key redacted");
            VZ_CHECK_MSG(redacted(params.value("token", "")), "token redacted");
            VZ_CHECK_MSG(redacted(params.value("password", "")), "password redacted");
            VZ_CHECK_MSG(redacted(params.value("secret", "")), "secret redacted");
            const json nested = params.value("nested", json::object());
            VZ_CHECK_MSG(redacted(nested.value("password", "")), "nested password redacted");
            VZ_CHECK_MSG(nested.value("keep", "") == "visible",
                         "non-sensitive values kept");
            VZ_CHECK_MSG(params.value("url", "") == "https://example.com:8443/path/to",
                         "url keeps scheme+host+path only: " + params.value("url", ""));
            VZ_CHECK_MSG(params.value("file_path", "") == "C:/workspace/src/app.ts",
                         "file_path not redacted");
        }
        VZ_CHECK_MSG(redact_raw.find("secret diff body") == std::string::npos &&
                         redact_raw.find("Bearer topsecret") == std::string::npos &&
                         redact_raw.find("secret_query") == std::string::npos &&
                         redact_raw.find("user:pass") == std::string::npos &&
                         redact_raw.find("hunter2") == std::string::npos,
                     "no sensitive plaintext persisted in registry.json");
    }

    // FIX-025: VIBEZOO_HOME override relocates the registry.
    {
        const auto env_home = vibezoo::platform::getenv_utf8("VIBEZOO_HOME");
        VZ_CHECK_MSG(env_home && !env_home->empty(), "sandbox sets VIBEZOO_HOME");
        if (env_home && !env_home->empty()) {
            const auto expected = vibezoo::platform::path_from_utf8(*env_home) /
                                  ".vibezoo-errors" / "registry.json";
            VZ_CHECK_MSG(vibezoo::storage::ErrorRegistry::instance().registry_path() == expected,
                         "registry_path honors VIBEZOO_HOME: " +
                             vibezoo::platform::path_to_utf8(
                                 vibezoo::storage::ErrorRegistry::instance().registry_path()));
            VZ_CHECK_MSG(vibezoo::storage::ipc::error_registry_path() == expected,
                         "ipc error_registry_path honors VIBEZOO_HOME");
        }
    }

    // FIX-076: type-poisoned registry entries must not throw.
    {
        const auto reg_path = reg.registry_path();
        vztest::write_text(
            reg_path, R"([{"id":null,"auto_fix_attempted":false},{"id":123},{"id":"ok"}])");
        bool threw = false;
        bool found = true;
        try {
            found = reg.mark_auto_fix("ffffffff", true);
        } catch (...) {
            threw = true;
        }
        VZ_CHECK_MSG(!threw && !found, "mark_auto_fix tolerates non-string ids without throwing");
        bool threw_match = false;
        bool marked = false;
        try {
            marked = reg.mark_auto_fix("ok", true);
        } catch (...) {
            threw_match = true;
        }
        VZ_CHECK_MSG(!threw_match && marked, "mark_auto_fix still matches a string id");
    }

    // FIX-076: type-poisoned IPC fields fall back without throwing.
    {
        using namespace vibezoo::storage::ipc;
        const std::string ws = (root / "ipc_poison").string();
        vztest::write_text(latest_upload_path(ws),
                           R"({"file_path":null,"file_name":123,"size":"big","mime_type":null,)"
                           R"("timestamp":null})");
        bool latest_threw = false;
        std::optional<UploadRecord> latest;
        try {
            latest = read_latest_upload(ws);
        } catch (...) {
            latest_threw = true;
        }
        VZ_CHECK_MSG(!latest_threw && latest && latest->file_path.empty() &&
                         latest->file_name.empty() && !latest->size.has_value() &&
                         latest->timestamp == 0,
                     "upload_from_json tolerates type-poisoned fields");
        vztest::write_text(dz_session_path(ws),
                           R"({"started_at":1e300,"action":123,"last_upload":{"file_path":null},)"
                           R"("history":[{"file_path":null,"file_name":123}]})");
        bool dz_threw = false;
        std::optional<DzSession> dz;
        try {
            dz = read_dz_session(ws);
        } catch (...) {
            dz_threw = true;
        }
        VZ_CHECK_MSG(!dz_threw && dz && dz->action == "dropzone_open" && dz->started_at == 0 &&
                         dz->history.size() == 1 && dz->history[0].file_path.empty(),
                     "read_dz_session tolerates type-poisoned fields");
        VZ_CHECK_MSG(coerce_timestamp_ms(json(1e300)) == 0 &&
                         coerce_timestamp_ms(json(-1e300)) == 0,
                     "coerce_timestamp_ms rejects out-of-range floats");
        VZ_CHECK_MSG(coerce_timestamp_ms(json(std::string("2026-12-28T03:34:56Z"))) > 0,
                     "coerce_timestamp_ms keeps ISO-8601 parsing");
    }

    // FUP-032: iterative anonymize_json survives 950-depth JSON and scrubs secrets/URLs.
    {
        std::string deep = "1";
        for (int i = 0; i < 950; ++i) deep = "{\"a\":" + deep + "}";
        const json deep_arg = json::parse(deep, nullptr, false);
        VZ_CHECK_MSG(!deep_arg.is_discarded(), "FUP-032 950-depth JSON parsed");
        const std::string rec_id = reg.record(
            "vz_deep", deep_arg, "Err",
            "failed https://user:pass@api.example.com/v1?api_key=SECRET123 Bearer ""sk-ant-1234567890" "1234567890",
            "unit.cpp:fup032", "trace " "sk-proj-ABCDEFGHI" "JKLMNOPQRSTUVWXYZ");
        VZ_CHECK_MSG(rec_id.size() == 8, "FUP-032 950-depth record succeeded without overflow");
        const std::string reg_raw = vztest::read_text(reg.registry_path());
        VZ_CHECK_MSG(reg_raw.find("SECRET123") == std::string::npos &&
                         reg_raw.find("user:pass") == std::string::npos &&
                         reg_raw.find("sk-ant-1234567890" "1234567890") == std::string::npos &&
                         reg_raw.find("sk-proj-ABCDEFGHI" "JKLMNOPQRSTUVWXYZ") == std::string::npos,
                     "FUP-032 exception_message and traceback scrub URLs and bearer/API tokens");
    }
}

// ---------------------------------------------------------------------------
// ast: parse fixture sources in 5 languages, symbol counts
// ---------------------------------------------------------------------------
void suite_ast(const std::filesystem::path& root) {
    vibezoo::test::suite_wave3_engine(root);
    const std::filesystem::path dir = root / "ast";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    const auto ts = dir / "sample.ts";
    const auto py = dir / "sample.py";
    const auto cpp = dir / "sample.cpp";
    const auto go = dir / "sample.go";
    const auto rs = dir / "sample.rs";
    vztest::write_text(ts, "export function tsFunc(a: number): number {\n  return a;\n}\n");
    vztest::write_text(py, "def py_func(a):\n    return a + 1\n");
    vztest::write_text(cpp, "int cpp_helper(int a) {\n    return a;\n}\n");
    vztest::write_text(go, "package main\n\nfunc goFunc() int {\n\treturn 1\n}\n");
    vztest::write_text(rs, "fn rustFunc() -> i32 {\n    1\n}\n");
    vztest::write_text(dir / "plain.txt", "not source\n");

    using vibezoo::ast::Grammar;
    VZ_CHECK(vibezoo::ast::grammar_for_extension(".ts") == Grammar::kTypescript);
    VZ_CHECK(vibezoo::ast::grammar_for_extension(".tsx") == Grammar::kTsx);
    VZ_CHECK(vibezoo::ast::grammar_for_extension(".py") == Grammar::kPython);
    VZ_CHECK(vibezoo::ast::grammar_for_extension(".cpp") == Grammar::kCpp);
    VZ_CHECK(vibezoo::ast::grammar_for_extension(".go") == Grammar::kGo);
    VZ_CHECK(vibezoo::ast::grammar_for_extension(".rs") == Grammar::kRust);
    VZ_CHECK(vibezoo::ast::is_supported_source(ts));
    VZ_CHECK(!vibezoo::ast::is_supported_source(dir / "plain.txt"));

    auto& engine = vibezoo::ast::AstEngine::instance();
    try {
        engine.assert_grammars_compatible();
        VZ_CHECK(true);
    } catch (const std::exception& e) {
        VZ_CHECK_MSG(false, std::string("grammar ABI check: ") + e.what());
    }

    VZ_CHECK_MSG(!engine.outline(ts).empty(), "ts outline non-empty");
    VZ_CHECK_MSG(!engine.functions(py).empty(), "python functions parsed");
    VZ_CHECK_MSG(!engine.functions(go).empty(), "go functions parsed");
    VZ_CHECK_MSG(!engine.functions(rs).empty(), "rust functions parsed");
    const auto cpp_functions = engine.functions(cpp);
    VZ_CHECK_MSG(std::any_of(cpp_functions.begin(), cpp_functions.end(), [](const auto& fn) {
                     return fn.name == "cpp_helper";
                 }),
                 "cpp functions contain cpp_helper through nested declarator");
    VZ_CHECK_MSG(!engine.outline(cpp).empty(), "cpp outline parsed");
    const auto cpp_outline = engine.outline(cpp);
    VZ_CHECK_MSG(std::any_of(cpp_outline.begin(), cpp_outline.end(), [](const auto& e) {
                     return e.name.find("cpp_helper") != std::string::npos;
                 }),
                 "cpp outline contains cpp_helper");

    const auto ts_hits = engine.find_identifier_nodes(ts, "tsFunc");
    VZ_CHECK_MSG(ts_hits.size() >= 1, "tsFunc identifier hits >= 1");

    // import_specifiers
    const auto dep = dir / "dep.ts";
    vztest::write_text(dep, "export const x = 1;\n");
    const auto importer = dir / "importer.ts";
    vztest::write_text(importer, "import { x } from \"./dep\";\nexport const y = x;\n");
    const auto specs = engine.import_specifiers(importer);
    VZ_CHECK_MSG(std::any_of(specs.begin(), specs.end(),
                             [](const std::string& s) { return s.find("./dep") != std::string::npos; }),
                 "import specifier ./dep found");

    // walker: `**/*.ts` must match TOP-LEVEL files too (used to become `.*+`
    // and miss them), and ignore rules are directory-scoped.
    {
        const std::filesystem::path wdir = dir / "walker";
        vztest::write_text(wdir / "top.ts", "export const a = 1;\n");
        vztest::write_text(wdir / "sub" / "mid.ts", "export const b = 2;\n");
        vztest::write_text(wdir / "sub" / "deep" / "low.ts", "export const c = 3;\n");
        const auto all_ts = vibezoo::ast::walk_workspace(wdir, "**/*.ts");
        VZ_CHECK_MSG(all_ts.size() == 3, "**/*.ts matches top-level + nested (got " +
                                             std::to_string(all_ts.size()) + ")");
        VZ_CHECK_MSG(vibezoo::ast::matches_file_patterns(wdir, wdir / "top.ts", "**/*.ts"),
                     "**/*.ts matches top.ts directly");
        vztest::write_text(wdir / "sub" / ".gitignore", "ignored.ts\n");
        vztest::write_text(wdir / "sub" / "ignored.ts", "export const d = 4;\n");
        vztest::write_text(wdir / "ignored.ts", "export const e = 5;\n");
        const auto filtered = vibezoo::ast::walk_workspace(wdir, "**/*.ts");
        VZ_CHECK_MSG(filtered.size() == 4,
                     "sub/.gitignore ignores sub/ignored.ts only, not top-level ignored.ts (got " +
                         std::to_string(filtered.size()) + ")");

        // vz_code_graph outline with a DIRECTORY target_path walks only that
        // subtree (used to walk the whole workspace).
        vztest::write_text(wdir / "pkg_a" / "a.ts", "export function inSubtree() { return 1; }\n");
        vztest::write_text(wdir / "pkg_b" / "b.ts", "export function outsideSubtree() { return 2; }\n");
        ServerContext sub_ctx;
        const json sub_args = {{"action", "outline"},
                               {"target_path", (wdir / "pkg_a").string()},
                               {"max_tokens", 4000}};
        const ToolResult sub_tr = vibezoo::tools::handle_code_graph(sub_args, sub_ctx);
        VZ_CHECK_MSG(!sub_tr.is_error, "subtree outline ok: " + sub_tr.text.substr(0, 200));
        VZ_CHECK_MSG(sub_tr.text.find("inSubtree") != std::string::npos,
                     "subtree outline includes pkg_a file: " + sub_tr.text.substr(0, 300));
        VZ_CHECK_MSG(sub_tr.text.find("outsideSubtree") == std::string::npos,
                     "subtree outline excludes pkg_b file: " + sub_tr.text.substr(0, 300));
    }

    // FUP-001: repeated AST outline/find_identifier_nodes must not leak TSTreeCursor.
    {
        std::string big_ts;
        for (int i = 0; i < 200; ++i) {
            big_ts += "export function fn_" + std::to_string(i) + "(x: number): number { return x + " +
                      std::to_string(i) + "; }\n";
        }
        const auto big_file = dir / "fup001_big.ts";
        vztest::write_text(big_file, big_ts);
        // Warm up once before measuring baseline.
        (void)engine.outline(big_file);
        (void)engine.find_identifier_nodes(big_file, "fn_0");
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS pmc_before{};
        PROCESS_MEMORY_COUNTERS pmc_after{};
        const bool have_before =
            K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc_before, sizeof(pmc_before)) != 0;
        for (int iter = 0; iter < 100; ++iter) {
            (void)engine.outline(big_file);
            (void)engine.find_identifier_nodes(big_file, "fn_10");
        }
        const bool have_after =
            K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc_after, sizeof(pmc_after)) != 0;
        if (have_before && have_after) {
            const std::int64_t growth = static_cast<std::int64_t>(pmc_after.WorkingSetSize) -
                                        static_cast<std::int64_t>(pmc_before.WorkingSetSize);
            VZ_CHECK_MSG(growth < 8 * 1024 * 1024,
                         "FUP-001 AST cursor leak check (RSS growth bytes=" +
                             std::to_string(growth) + ")");
        }
#else
        // Windows-only: K32GetProcessMemoryInfo working-set probe; the repeated
        // outline loop still exercises the cursor path on POSIX.
        for (int iter = 0; iter < 100; ++iter) {
            (void)engine.outline(big_file);
            (void)engine.find_identifier_nodes(big_file, "fn_10");
        }
#endif
    }

    // FUP-004: collect_outline must not emit duplicate arrow functions or leak inner locals.
    {
        const auto out_ts = dir / "fup004_outline.ts";
        vztest::write_text(
            out_ts,
            "export const f = () => { const inner = () => {}; return inner(); };\n"
            "export class C {\n"
            "  m() { const helper = () => 1; return helper(); }\n"
            "  arrow = () => 2;\n"
            "}\n");
        const auto syms = engine.outline(out_ts);
        int f_count = 0, inner_count = 0, c_count = 0, cm_count = 0, carrow_count = 0, helper_count = 0;
        for (const auto& s : syms) {
            if (s.name == "f") ++f_count;
            if (s.name == "inner" || s.name.find("inner") != std::string::npos) ++inner_count;
            if (s.name == "C") ++c_count;
            if (s.name == "m" || s.name == "C::m") ++cm_count;
            if (s.name == "arrow" || s.name == "C::arrow") ++carrow_count;
            if (s.name.find("helper") != std::string::npos) ++helper_count;
        }
        VZ_CHECK_MSG(f_count == 1 && inner_count == 0 && c_count == 1 && cm_count == 1 &&
                         carrow_count == 1 && helper_count == 0,
                     "FUP-004 TS outline has no duplicates or leaked locals (f=" +
                         std::to_string(f_count) + " inner=" + std::to_string(inner_count) +
                         " arrow=" + std::to_string(carrow_count) + " helper=" +
                         std::to_string(helper_count) + ")");
        const auto out_py = dir / "fup004_nested.py";
        vztest::write_text(out_py, "def outer():\n    def inner():\n        pass\n");
        const auto py_syms = engine.outline(out_py);
        bool has_outer = false, has_inner = false;
        for (const auto& s : py_syms) {
            if (s.name == "outer") has_outer = true;
            if (s.name == "inner" || s.name.find("inner") != std::string::npos) has_inner = true;
        }
        VZ_CHECK_MSG(has_outer && has_inner, "FUP-004 Python nested def keeps outer and inner");
    }

    // FUP-005: LRU eviction past the 256-entry cap must erase lru_positions_
    // alongside lru_order_ and cache_. AstEngine exposes no cache accessor, so
    // the invariant is measured through the process heap: every evicted path
    // leaks one map node + key buffer when erase_lru forgets
    // lru_positions_.erase(pos), while the fixed code keeps the in-use heap
    // flat once the cache is saturated. A throwaway map of the same shape is
    // the positive control proving the probe sees these allocations.
    {
#ifdef _WIN32
        auto heap_in_use = []() -> long long {
            HANDLE heap = ::GetProcessHeap();
            if (heap == nullptr || ::HeapLock(heap) == FALSE) return -1;
            long long total = 0;
            PROCESS_HEAP_ENTRY entry{};
            while (::HeapWalk(heap, &entry) != FALSE) {
                if ((entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0) {
                    total += static_cast<long long>(entry.cbData);
                }
            }
            ::HeapUnlock(heap);
            return total;
        };
        const long long baseline = heap_in_use();
        long long control_growth = -1;
        {
            std::unordered_map<std::string, int> control;
            for (int i = 0; i < 1000; ++i) {
                control.emplace("lru_control_" + std::to_string(i) + "_" + std::string(120, 'c'),
                                i);
            }
            control_growth = heap_in_use() - baseline;
        }
        VZ_CHECK_MSG(baseline > 0 && control_growth > 100 * 1024,
                     "FUP-005 heap probe sees the LRU map node shape (control growth=" +
                         std::to_string(control_growth) + " bytes)");
#else
        // Windows-only: HeapWalk in-use heap probe; POSIX keeps the eviction cycle.
#endif

        const auto lru_dir = dir / "fup005_lru";
        std::filesystem::create_directories(lru_dir, ec);
        auto pass_through = [&](int i) {
            const auto p =
                lru_dir / ("evict_" + std::to_string(i) + "_" + std::string(120, 'n') + ".ts");
            vztest::write_text(p, "export function fn_" + std::to_string(i) + "() { return " +
                                      std::to_string(i) + "; }\n");
            return engine.snapshot(p) ? 1 : 0;
        };
        int parsed = 0;
        // 300 files saturate the 256-entry cache; the next 700 evict LRU entries.
        for (int i = 0; i < 300; ++i) parsed += pass_through(i);
#ifdef _WIN32
        const long long steady = heap_in_use();
#endif
        for (int i = 300; i < 1000; ++i) parsed += pass_through(i);
        VZ_CHECK_MSG(parsed == 1000, "FUP-005 1000 distinct files parsed (" +
                                         std::to_string(parsed) + ")");
#ifdef _WIN32
        const long long after = heap_in_use();
        VZ_CHECK_MSG(steady > 0 && after > 0 && after - steady < 64 * 1024,
                     "FUP-005 700 LRU evictions leak no lru_positions_ nodes (heap grew " +
                         std::to_string(after - steady) + " bytes)");
#endif
        // The first file was evicted long ago: re-reading it must parse it anew.
        const auto first_again = lru_dir / ("evict_0_" + std::string(120, 'n') + ".ts");
        const auto reread = engine.snapshot(first_again);
        VZ_CHECK_MSG(reread && reread.text && reread.text->find("fn_0") != std::string::npos,
                     "FUP-005 evicted first file is re-read with its original text");
    }

    // FUP-028: find_declarator_name/find_declared_name cap recursion at 64
    // levels, so a 2,000-deep parenthesised declarator must outline without
    // overflowing the stack. Ordinary nesting still resolves its symbol, and
    // the deep fixture is refused by the cap instead of walking it.
    {
        auto nested_fn = [](int depth, const char* id) {
            std::string code = "int ";
            code.append(static_cast<std::size_t>(depth), '(');
            code += id;
            code.append(static_cast<std::size_t>(depth), ')');
            code += "(void) { return 0; }\n";
            return code;
        };
        const auto shallow_c = dir / "fup028_shallow.c";
        vztest::write_text(shallow_c, nested_fn(20, "fup028_shallow"));
        const auto shallow_syms = engine.outline(shallow_c);
        VZ_CHECK_MSG(shallow_syms.size() == 1 && shallow_syms[0].name == "fup028_shallow",
                     "FUP-028 20-deep nested C declarator yields its symbol (got " +
                         (shallow_syms.empty() ? std::string("<none>") : shallow_syms[0].name) +
                         ")");

        const auto deep_fn = dir / "fup028_deep_fn.c";
        vztest::write_text(deep_fn, nested_fn(2000, "fup028_deep_fn"));
        const auto deep_syms = engine.outline(deep_fn);
        VZ_CHECK_MSG(deep_syms.empty(),
                     "FUP-028 2,000-deep C declarator completes and is depth-capped (entries=" +
                         std::to_string(deep_syms.size()) + ")");

        std::string deep_decl = "int ";
        deep_decl.append(2000, '(');
        deep_decl += "x";
        deep_decl.append(2000, ')');
        deep_decl += ";\n";
        const auto deep_c = dir / "fup028_deep.c";
        vztest::write_text(deep_c, deep_decl);
        const auto decl_syms = engine.outline(deep_c);
        VZ_CHECK_MSG(decl_syms.empty(),
                     "FUP-028 2,000-deep C declaration completes safely (entries=" +
                         std::to_string(decl_syms.size()) + ")");
    }
}

// ---------------------------------------------------------------------------
// code_graph: outline line numbers exact
// ---------------------------------------------------------------------------
void suite_code_graph(const std::filesystem::path& root) {
    const std::filesystem::path dir = root / "code_graph";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto file = dir / "lines.ts";
    vztest::write_text(file,
                       "// header comment\n"
                       "export function firstLine() {\n"
                       "  return 1;\n"
                       "}\n"
                       "\n"
                       "class SecondThing {\n"
                       "  run() { return 2; }\n"
                       "}\n");

    auto& engine = vibezoo::ast::AstEngine::instance();
    const auto entries = engine.outline(file);
    const auto first = std::find_if(entries.begin(), entries.end(), [](const auto& e) {
        return e.name == "firstLine";
    });
    VZ_CHECK_MSG(first != entries.end(), "firstLine in outline");
    if (first != entries.end()) {
        VZ_CHECK_MSG(first->start_line == 2,
                     "firstLine start_line == 2 (got " + std::to_string(first->start_line) + ")");
        VZ_CHECK_MSG(first->end_line == 4,
                     "firstLine end_line == 4 (got " + std::to_string(first->end_line) + ")");
        VZ_CHECK_MSG(first->exported, "firstLine marked exported");
    }
    const auto second = std::find_if(entries.begin(), entries.end(), [](const auto& e) {
        return e.name == "SecondThing";
    });
    VZ_CHECK_MSG(second != entries.end(), "SecondThing in outline");
    if (second != entries.end()) {
        VZ_CHECK_MSG(second->start_line == 6,
                     "SecondThing start_line == 6 (got " + std::to_string(second->start_line) + ")");
    }

    // Handler-level outline over the single file.
    ServerContext ctx;
    ctx.workspace_root = dir.string();
    const json args = {{"action", "outline"},
                       {"target_path", dir.string()},
                       {"max_tokens", 4000}};
    const ToolResult tr = vibezoo::tools::handle_code_graph(args, ctx);
    VZ_CHECK_MSG(!tr.is_error, "handle_code_graph outline ok: " + tr.text.substr(0, 200));
    VZ_CHECK_MSG(tr.text.find("firstLine") != std::string::npos, "handler outline firstLine");
    VZ_CHECK_MSG(tr.text.find("L2-4") != std::string::npos,
                 "handler outline exact range L2-4: " + tr.text.substr(0, 400));

    const auto python = dir / "verify_shape.py";
    vztest::write_text(python,
                       "#!/usr/bin/env python3\n"
                       "\"\"\"Regression fixture.\"\"\"\n"
                       "import sys\n"
                       "\n"
                       "def sha256(path):\n"
                       "    return path\n"
                       "\n"
                       "def source_for(rel):\n"
                       "    return rel\n"
                       "\n"
                       "def parse_manifest(path):\n"
                       "    return path\n"
                       "\n"
                       "def main(argv):\n"
                       "    def check(name, ok, detail=\"\"):\n"
                       "        return name\n"
                       "    return check(str(len(argv))) + str(sha256(\"x\"))\n"
                       "\n"
                       "if __name__ == \"__main__\":\n"
                       "    sys.exit(main(sys.argv))\n");
    const auto python_entries = engine.outline(python);
    VZ_CHECK_MSG(python_entries.size() == 5,
                 "python outline lists four module functions and one nested function: " +
                     std::to_string(python_entries.size()));
    const auto python_name = [&](std::string_view name) {
        return std::find_if(python_entries.begin(), python_entries.end(), [&](const auto& entry) {
            return entry.name == name;
        });
    };
    for (const auto& [name, start, end] :
         std::vector<std::tuple<std::string, std::size_t, std::size_t>>{
             {"sha256", 5, 6}, {"source_for", 8, 9}, {"parse_manifest", 11, 12},
             {"main", 14, 17}, {"check", 15, 16}}) {
        const auto found = python_name(name);
        VZ_CHECK_MSG(found != python_entries.end(), "python outline contains " + name);
        if (found != python_entries.end()) {
            VZ_CHECK_MSG(found->start_line == start && found->end_line == end,
                         "python outline range for " + name + ": " +
                             std::to_string(found->start_line) + "-" +
                             std::to_string(found->end_line));
            VZ_CHECK_MSG(found->signature.starts_with("def " + name),
                         "python outline signature for " + name + ": " + found->signature);
        }
    }
    VZ_CHECK_MSG(std::none_of(python_entries.begin(), python_entries.end(),
                             [](const auto& entry) { return entry.kind == "namespace"; }),
                 "python outline never synthesizes a namespace from a function name");
    const auto python_outline = vibezoo::tools::handle_code_graph(
        {{"action", "outline"}, {"target_path", python.string()}, {"max_tokens", 4000}}, ctx);
    VZ_CHECK_MSG(!python_outline.is_error && python_outline.text.find("namespace") == std::string::npos &&
                     python_outline.text.find("`check` L15-16") != std::string::npos,
                 "python handler outline includes nested check with exact range: " + python_outline.text);

    vztest::write_text(dir / "single.ts",
                       "export function helper(): number { return 1; }\n"
                       "export function mainEntry(): number { return helper(); }\n");
    vztest::write_text(dir / "sibling.ts",
                       "export function siblingOnly(): number { return 2; }\n");
    const auto single_graph = vibezoo::tools::handle_code_graph(
        {{"action", "call_graph"}, {"target_path", (dir / "single.ts").string()},
         {"depth", 2}, {"max_tokens", 4000}},
        ctx);
    VZ_CHECK_MSG(!single_graph.is_error && single_graph.text.find("Files scanned: 1") != std::string::npos &&
                     single_graph.text.find("`mainEntry` -> `helper`") != std::string::npos &&
                     single_graph.text.find("siblingOnly") == std::string::npos &&
                     single_graph.text.find("firstLine") == std::string::npos,
                 "single-file call_graph confines scan and prints caller -> callee: " + single_graph.text);
    const auto dead_heading = single_graph.text.find("### Unreferenced functions");
    const auto files_line = single_graph.text.find("Files scanned:");
    const std::string dead = dead_heading == std::string::npos || files_line == std::string::npos
                                 ? std::string{}
                                 : single_graph.text.substr(dead_heading, files_line - dead_heading);
    VZ_CHECK_MSG(dead.find("`mainEntry`") != std::string::npos && dead.find("`helper`") == std::string::npos,
                 "single-file unreferenced list contains only in-file unreferenced functions: " + dead);

    const auto python_graph = vibezoo::tools::handle_code_graph(
        {{"action", "call_graph"}, {"target_path", python.string()},
         {"depth", 2}, {"max_tokens", 4000}},
        ctx);
    VZ_CHECK_MSG(!python_graph.is_error && python_graph.text.find("Files scanned: 1") != std::string::npos &&
                     python_graph.text.find("`main` -> `sha256`") != std::string::npos &&
                     python_graph.text.find("`sha256` -> `main`") == std::string::npos,
                 "python module calls do not leak into the first function scope: " + python_graph.text);

    {
        const std::filesystem::path config_home = root / "code_graph_config_home";
        const std::filesystem::path workspace = root / "code_graph_config_ws";
        vztest::write_text(config_home / "config.json",
                           R"({"code_graph":{"exclude":["**/*.generated.ts"],)"
                           R"("max_file_bytes":65536}})");
        vztest::write_text(workspace / "keep.ts",
                           "export function target(): number { return 1; }\n"
                           "export const use = target;\n");
        vztest::write_text(workspace / "skip.generated.ts",
                           "export function target(): number { return 2; }\n"
                           "export const use = target;\n");
        vztest::write_text(workspace / "big.ts", std::string(70 * 1024, 'x'));
        const auto references = call_tool_with_home(
            config_home, workspace, "vz_code_graph",
            {{"action", "references"}, {"target_path", workspace.string()},
             {"symbol", "target"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(references.spawned && !references.is_error,
                     "configured code_graph references runs over serve-stdio");
        VZ_CHECK_MSG(references.text.find("keep.ts") != std::string::npos &&
                         references.text.find("skip.generated.ts") == std::string::npos,
                     "code_graph exclude glob removes generated files from references");
        const auto outline = call_tool_with_home(
            config_home, workspace, "vz_code_graph",
            {{"action", "outline"}, {"target_path", workspace.string()}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(outline.text.find("- Skipped 1 oversized files (>65536 bytes)") !=
                         std::string::npos,
                     "outline reports the oversized-file skip count and limit");
        VZ_CHECK_MSG(outline.stderr_text.empty(), "configured code_graph keeps stderr at 0 bytes");
    }

    // ---- FIX-007/026/034/077 regressions ----------------------------------
    {
        const std::filesystem::path fx = root / "code_graph_fx";
        vztest::write_text(fx / "src" / "core" / "util.ts",
                           "export function utilFn(n: number): number { return n + 1; }\n");
        vztest::write_text(fx / "src" / "app" / "main.ts",
                           "import fs from \"fs\";\n"
                           "import { utilFn } from \"../core/util\";\n"
                           "\n"
                           "export function appMain(n: number): number {\n"
                           "  return utilFn(n) + (fs.constants ? 0 : 1);\n"
                           "}\n");
        vztest::write_text(fx / "cyc" / "a.ts", "import \"./b\";\nexport function cycA() { return 1; }\n");
        vztest::write_text(fx / "cyc" / "b.ts", "import \"./c\";\nexport function cycB() { return 2; }\n");
        vztest::write_text(fx / "cyc" / "c.ts", "import \"./a\";\nexport function cycC() { return 3; }\n");
        vztest::write_text(fx / "classes.ts",
                           "class A { run() { return 1; } callSelf() { return this.run(); } }\n"
                           "class B { run() { return 2; } }\n");
        vztest::write_text(fx / "getdef.ts", "export function get() { return 1; }\n");
        vztest::write_text(fx / "getuse.ts",
                           "declare const http: { get(url: string): unknown };\n"
                           "export function useHttp() { return http.get(\"/x\"); }\n");

        ServerContext fx_ctx;
        fx_ctx.workspace_root = fx.string();
        const auto cg = [&](const json& args) {
            return vibezoo::tools::handle_code_graph(args, fx_ctx);
        };

        // FIX-007: dependencies must show internal edges (relative keys) and,
        // with include_external, external packages.
        const auto deps = cg({{"action", "dependencies"},
                              {"include_external", true},
                              {"max_tokens", 4000}});
        VZ_CHECK_MSG(!deps.is_error, "fx dependencies ok: " + deps.text.substr(0, 300));
        VZ_CHECK_MSG(deps.text.find("- `src/app/main.ts` ->") != std::string::npos &&
                         deps.text.find("`src/core/util.ts`") != std::string::npos,
                     "dependencies lists the internal edge: " + deps.text.substr(0, 800));
        VZ_CHECK_MSG(deps.text.find("`fs`") != std::string::npos,
                     "include_external lists the external package: " + deps.text.substr(0, 800));
        const auto deps_plain = cg({{"action", "dependencies"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(deps_plain.text.find("`fs`") == std::string::npos,
                     "external package hidden without include_external: " +
                         deps_plain.text.substr(0, 800));

        // FIX-026: a narrow target never narrows the dependencies workspace.
        const auto deps_narrow =
            cg({{"action", "dependencies"}, {"target_path", "src/core/util.ts"},
                {"max_tokens", 4000}});
        VZ_CHECK_MSG(deps_narrow.text.find("`src/app/main.ts`") != std::string::npos &&
                         deps_narrow.text.find("`src/core/util.ts`") != std::string::npos,
                     "dependencies spans the workspace with a narrow target: " +
                         deps_narrow.text.substr(0, 800));

        // FIX-007/026: impact(file) reports the reverse importer.
        const auto imp =
            cg({{"action", "impact"}, {"target_path", "src/core/util.ts"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(!imp.is_error, "fx impact ok: " + imp.text.substr(0, 300));
        VZ_CHECK_MSG(imp.text.find("- Reverse importer: `src/app/main.ts` -> `src/core/util.ts`") !=
                         std::string::npos,
                     "impact lists the reverse importer: " + imp.text.substr(0, 800));

        // FIX-026: impact(directory) seeds every file under the directory.
        const auto imp_dir =
            cg({{"action", "impact"}, {"target_path", "src/core"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(
            imp_dir.text.find("- Reverse importer: `src/app/main.ts` -> `src/core/util.ts`") !=
                std::string::npos,
            "directory impact seeds its subtree: " + imp_dir.text.substr(0, 800));

        // FUP-030: call_graph with a directory target scopes strictly to that subtree.
        const auto dir_cg =
            cg({{"action", "call_graph"}, {"target_path", "src"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(dir_cg.text.find("cycA") == std::string::npos &&
                         dir_cg.text.find("appMain") != std::string::npos,
                     "FUP-030 directory call_graph scopes to src subtree: " +
                         dir_cg.text.substr(0, 800));

        // FIX-034: the import cycle prints in forward direction.
        const auto deps_cyc = cg({{"action", "dependencies"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(
            deps_cyc.text.find("- cyc/a.ts -> cyc/b.ts -> cyc/c.ts -> cyc/a.ts") !=
                std::string::npos,
            "cycle printed forward: " + deps_cyc.text.substr(0, 800));

        // FIX-034: A::run and B::run stay distinct; this.run() resolves to
        // the caller's own type instead of merging or guessing.
        const auto cls_graph =
            cg({{"action", "call_graph"}, {"depth", 3}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(cls_graph.text.find("`classes.ts::A::run`") != std::string::npos &&
                         cls_graph.text.find("`classes.ts::B::run`") != std::string::npos,
                     "A::run and B::run are separate nodes: " + cls_graph.text);
        VZ_CHECK_MSG(cls_graph.text.find("`callSelf` -> `classes.ts::A::run`") !=
                         std::string::npos,
                     "method call binds to the caller's type: " + cls_graph.text);

        // FIX-034: obj.get() must never bind to the workspace-unique free
        // function get(); symbol queries print Callers/Callees and skip the
        // global unreferenced dump.
        const auto get_graph =
            cg({{"action", "call_graph"}, {"symbol", "get"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(get_graph.text.find("### Callers") != std::string::npos,
                     "symbol call_graph has a Callers section: " + get_graph.text);
        VZ_CHECK_MSG(get_graph.text.find("useHttp") == std::string::npos,
                     "obj.get() does not bind to free function get(): " + get_graph.text);
        VZ_CHECK_MSG(get_graph.text.find("Unreferenced") == std::string::npos,
                     "symbol query skips the unreferenced dump: " + get_graph.text);
        const auto am_graph =
            cg({{"action", "call_graph"}, {"symbol", "appMain"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(am_graph.text.find("- `appMain` -> `utilFn`") != std::string::npos,
                     "symbol callees printed: " + am_graph.text);
        VZ_CHECK_MSG(am_graph.text.find("### Callers") != std::string::npos &&
                         am_graph.text.find("Unreferenced") == std::string::npos,
                     "symbol query has Callers and no unreferenced dump: " + am_graph.text);
        const auto uf_graph =
            cg({{"action", "call_graph"}, {"symbol", "utilFn"}, {"max_tokens", 4000}});
        VZ_CHECK_MSG(uf_graph.text.find("### Callers") != std::string::npos &&
                         uf_graph.text.find("- `appMain` -> `utilFn`") != std::string::npos,
                     "symbol callers printed: " + uf_graph.text);

        // FIX-077: summary lines survive max_tokens truncation.
        const auto trunc =
            cg({{"action", "call_graph"}, {"depth", 1}, {"max_tokens", 64}});
        VZ_CHECK_MSG(!trunc.is_error && trunc.text.find("Files scanned:") != std::string::npos,
                     "Files scanned survives max_tokens=64: " + trunc.text);

        // FIX-077: schema default moved to 2000.
        VZ_CHECK_MSG(std::string_view(vibezoo::mcp::kToolDefinitions[0].input_schema)
                             .find("\"max_tokens\":{\"type\":\"integer\",\"default\":2000") !=
                         std::string_view::npos,
                     "code_graph max_tokens schema default is 2000");
    }

    // FUP-009: internal dependency resolution across TS (.js->.ts, require), C++, Python, Rust, Go.
    {
        const std::filesystem::path multi = dir / "fup009_multi";
        std::filesystem::create_directories(multi / "src", ec);
        vztest::write_text(multi / "utils.ts", "export const u = 1;\n");
        vztest::write_text(multi / "ts_main.ts",
                           "import { u } from './utils.js';\n"
                           "const cjs = require('./utils');\n"
                           "import { bad } from '../../../../outside.ts';\n"
                           "export const m = u + cjs + bad;\n");
        vztest::write_text(multi / "my_header.h", "int hdr_fn();\n");
        vztest::write_text(multi / "cpp_main.cpp", "#include \"my_header.h\"\nint run() { return hdr_fn(); }\n");
        vztest::write_text(multi / "py_helper.py", "def assist():\n    return 1\n");
        vztest::write_text(multi / "py_main.py", "from . import py_helper\nfrom .py_helper import assist\n");
        vztest::write_text(multi / "src" / "sub_mod.rs", "pub struct Runner;\n");
        vztest::write_text(multi / "src" / "lib.rs", "mod sub_mod;\nuse crate::sub_mod::Runner;\n");
        vztest::write_text(multi / "go.mod", "module example.com/fup009\n\ngo 1.21\n");
        vztest::write_text(multi / "subpkg" / "helper.go", "package subpkg\nfunc Help() int { return 1 }\n");
        vztest::write_text(multi / "main.go",
                           "package main\nimport \"example.com/fup009/subpkg\"\nfunc main() { subpkg.Help() }\n");
        ServerContext mctx;
        mctx.workspace_root = vibezoo::platform::path_to_utf8(multi);
        const auto dep_res = vibezoo::tools::handle_code_graph(
            {{"action", "dependencies"},
             {"target_path", multi.string()},
             {"include_external", false},
             {"max_tokens", 8000}},
            mctx);
        VZ_CHECK_MSG(!dep_res.is_error, "FUP-009 multi-lang dependencies ok: " + dep_res.text.substr(0, 200));
        VZ_CHECK_MSG(dep_res.text.find("ts_main.ts") != std::string::npos &&
                         dep_res.text.find("utils.ts") != std::string::npos,
                     "FUP-009 TS .js->.ts / require resolved: " + dep_res.text.substr(0, 800));
        VZ_CHECK_MSG(dep_res.text.find("my_header.h") != std::string::npos,
                     "FUP-009 C++ include resolved: " + dep_res.text.substr(0, 800));
        VZ_CHECK_MSG(dep_res.text.find("py_helper.py") != std::string::npos,
                     "FUP-009 Python relative import resolved: " + dep_res.text.substr(0, 800));
        VZ_CHECK_MSG(dep_res.text.find("sub_mod.rs") != std::string::npos,
                     "FUP-009 Rust mod/crate resolved: " + dep_res.text.substr(0, 800));
        VZ_CHECK_MSG(dep_res.text.find("subpkg") != std::string::npos,
                     "FUP-009 Go module internal import resolved: " + dep_res.text.substr(0, 800));
    }
}

// ---------------------------------------------------------------------------
// refactor: fuzzy >=0.85, pure deletion, \n literal safety, rollback
// ---------------------------------------------------------------------------
void suite_refactor(const std::filesystem::path& root) {
    const std::filesystem::path dir = root / "refactor";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ServerContext ctx;

    // Fuzzy match (search line differs by whitespace; similarity >= 0.85).
    {
        const auto file = dir / "fuzzy.txt";
        vztest::write_text(file, "const alpha = 1;\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nconst   alpha = 1;\n=======\n"
                                   "const alpha = 2;\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "fuzzy patch applied: " + tr.text.substr(0, 300));
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.find("alpha = 2") != std::string::npos &&
                         after.find("alpha = 1") == std::string::npos,
                     "fuzzy patch rewrote the line: " + after);
    }

    // Pure deletion (empty replacement block).
    {
        const auto file = dir / "del.txt";
        vztest::write_text(file, "keep\nremove me\ntail\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nremove me\n=======\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "deletion patch applied: " + tr.text.substr(0, 300));
        VZ_CHECK_MSG(vztest::read_text(file) == "keep\ntail\n",
                     "line deleted with its newline: " + vztest::read_text(file));
    }

    // Roo Code-style location header (:start_line:N + -------) must be
    // stripped from the search text, not matched against the file.
    {
        const auto file = dir / "roo_header.txt";
        vztest::write_text(file, "# myownsettings — Zoo Code Research Pipeline Settings\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff",
                            "<<<<<<< SEARCH\n:start_line:1\n-------\n"
                            "# myownsettings — Zoo Code Research Pipeline Settings\n"
                            "=======\n"
                            "# myownsettings — Zoo Code Research Pipeline Settings (test)\n"
                            ">>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "roo-header patch applied: " + tr.text.substr(0, 300));
        VZ_CHECK_MSG(vztest::read_text(file).find("(test)") != std::string::npos,
                     "roo-header patch rewrote the line: " + vztest::read_text(file));
        // :start_line: + :end_line: variant.
        const json args2 = {{"action", "patch"},
                            {"target_path", dir.string()},
                            {"path", file.string()},
                            {"diff",
                             "<<<<<<< SEARCH\n:start_line:1\n:end_line:1\n-------\n"
                             "# myownsettings — Zoo Code Research Pipeline Settings (test)\n"
                             "=======\n"
                             "# myownsettings — Zoo Code Research Pipeline Settings (done)\n"
                             ">>>>>>> REPLACE"},
                            {"dry_run", false}};
        const ToolResult tr2 = vibezoo::tools::handle_refactor(args2, ctx);
        VZ_CHECK_MSG(!tr2.is_error, "start+end header patch applied: " + tr2.text.substr(0, 300));
        VZ_CHECK_MSG(vztest::read_text(file).find("(done)") != std::string::npos,
                     "start+end header patch rewrote the line: " + vztest::read_text(file));
        // A ':'-prefixed line NOT followed by a dash separator stays content.
        const auto file2 = dir / "roo_header2.txt";
        vztest::write_text(file2, ":start_line:1\ntail\n");
        const json args3 = {{"action", "patch"},
                            {"target_path", dir.string()},
                            {"path", file2.string()},
                            {"diff",
                             "<<<<<<< SEARCH\n:start_line:1\ntail\n=======\nhead\n"
                             ">>>>>>> REPLACE"},
                            {"dry_run", false}};
        const ToolResult tr3 = vibezoo::tools::handle_refactor(args3, ctx);
        VZ_CHECK_MSG(!tr3.is_error, "colon line without separator is content: " + tr3.text.substr(0, 200));
    }

    // Single-line diff with literal \n escapes (no real newlines in payload).
    {
        const auto file = dir / "lit.txt";
        vztest::write_text(file, "line1\nline2\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff",
                            "<<<<<<< SEARCH\\nline2\\n=======\\nline2-changed\\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "literal-\\n patch applied: " + tr.text.substr(0, 300));
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.find("line2-changed") != std::string::npos &&
                         after.find("line1") != std::string::npos,
                     "literal \\n diff decoded correctly: " + after);
    }

    // Rollback: second target read-only makes atomic commit fail after the
    // first file was written; both files must end up untouched.
#ifdef _WIN32
    {
        const auto a = dir / "ra.txt";
        const auto b = dir / "rb.txt";
        vztest::write_text(a, "original A content\n");
        vztest::write_text(b, "original B content\n");
        SetFileAttributesW(b.wstring().c_str(), FILE_ATTRIBUTE_READONLY);

        json edit_a = {{"path", a.string()},
                       {"diff", "<<<<<<< SEARCH\noriginal A content\n=======\n"
                                "new A content\n>>>>>>> REPLACE"}};
        json edit_b = {{"path", b.string()},
                       {"diff", "<<<<<<< SEARCH\noriginal B content\n=======\n"
                                "new B content\n>>>>>>> REPLACE"}};
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"edits", json::array({edit_a, edit_b})},
                           {"dry_run", false}};
        bool threw = false;
        std::string message;
        try {
            const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
            message = tr.text;
        } catch (const std::exception& e) {
            threw = true;
            message = e.what();
        }
        SetFileAttributesW(b.wstring().c_str(), FILE_ATTRIBUTE_NORMAL);
        VZ_CHECK_MSG(threw, "commit over read-only file throws: " + message);
        VZ_CHECK_MSG(message.find("atomic commit failed") != std::string::npos &&
                         message.find('(') != std::string::npos,
                     "commit failure includes OS error text: " + message);
        VZ_CHECK_MSG(vztest::read_text(a) == "original A content\n",
                     "first file rolled back: " + vztest::read_text(a));
        VZ_CHECK_MSG(vztest::read_text(b) == "original B content\n",
                     "read-only file untouched: " + vztest::read_text(b));
    }
#endif  // Windows-only: FILE_ATTRIBUTE_READONLY commit-failure fixture.

    // BOM preservation: dry run leaves the file byte-identical, commit keeps
    // the 3-byte EF BB BF prefix, and rollback restores the BOM file exactly.
    {
        const auto file = dir / "bom.txt";
        const std::string bom("\xEF\xBB\xBF", 3);
        const std::string original = bom + "first line\nsecond line\n";
        vztest::write_text(file, original);
        const json dry = {{"action", "patch"},
                          {"target_path", dir.string()},
                          {"path", file.string()},
                          {"diff", "<<<<<<< SEARCH\nsecond line\n=======\nsecond changed\n>>>>>>> REPLACE"},
                          {"dry_run", true}};
        const ToolResult dry_res = vibezoo::tools::handle_refactor(dry, ctx);
        VZ_CHECK_MSG(!dry_res.is_error, "BOM dry_run ok: " + dry_res.text.substr(0, 200));
        VZ_CHECK_MSG(vztest::read_text(file) == original, "BOM dry_run leaves file byte-identical");
        const json commit = {{"action", "patch"},
                             {"target_path", dir.string()},
                             {"path", file.string()},
                             {"diff", "<<<<<<< SEARCH\nsecond line\n=======\nsecond changed\n>>>>>>> REPLACE"},
                             {"dry_run", false}};
        const ToolResult commit_res = vibezoo::tools::handle_refactor(commit, ctx);
        VZ_CHECK_MSG(!commit_res.is_error, "BOM commit ok: " + commit_res.text.substr(0, 200));
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.rfind(bom, 0) == 0,
                     "BOM preserved after commit (first 3 bytes intact)");
        VZ_CHECK_MSG(after.find("second changed") != std::string::npos &&
                         after.find("first line") != std::string::npos,
                     "BOM file body patched: " + after.substr(3));

        // Rollback: second target read-only -> commit throws -> BOM file must be
        // restored byte-identically including the BOM prefix.
#ifdef _WIN32
        const auto lock_file = dir / "bom_readonly.txt";
        vztest::write_text(lock_file, "to be replaced\n");
        SetFileAttributesW(lock_file.wstring().c_str(), FILE_ATTRIBUTE_READONLY);
        json edit_bom = {{"path", file.string()},
                         {"diff", "<<<<<<< SEARCH\nfirst line\n=======\nfirst changed\n>>>>>>> REPLACE"}};
        json edit_ro = {{"path", lock_file.string()},
                        {"diff", "<<<<<<< SEARCH\nto be replaced\n=======\nreplaced\n>>>>>>> REPLACE"}};
        const json multi = {{"action", "patch"},
                            {"target_path", dir.string()},
                            {"edits", json::array({edit_bom, edit_ro})},
                            {"dry_run", false}};
        bool threw = false;
        try {
            vibezoo::tools::handle_refactor(multi, ctx);
        } catch (const std::exception&) {
            threw = true;
        }
        SetFileAttributesW(lock_file.wstring().c_str(), FILE_ATTRIBUTE_NORMAL);
        VZ_CHECK_MSG(threw, "BOM rollback path throws on read-only sibling");
        VZ_CHECK_MSG(vztest::read_text(file) == after,
                     "BOM file rolled back byte-identically after failed commit");
#else
        // Windows-only: FILE_ATTRIBUTE_READONLY commit-failure fixture.
#endif
    }

    // Ellipsis with TWO blocks where the first changes line counts: the scope
    // check of the second block must run against the in-memory buffer, not the
    // stale on-disk file whose line numbers now point at the wrong function.
    {
        const auto file = dir / "ellipsis_two.ts";
        vztest::write_text(file,
                           "export function alpha(): number {\n"
                           "  const a = 1;\n"
                           "  return a;\n"
                           "}\n"
                           "\n"
                           "export function beta(): number {\n"
                           "  return 2;\n"
                           "}\n");
        const std::string diff =
            "<<<<<<< SEARCH\n"
            "export function alpha(): number {\n"
            "  // ...\n"
            "  return a;\n"
            "=======\n"
            "export function alpha(): number {\n"
            "  const inserted = 1;\n"
            "  const inserted2 = 2;\n"
            "  // ...\n"
            "  return a;\n"
            ">>>>>>> REPLACE\n"
            "<<<<<<< SEARCH\n"
            "export function beta(): number {\n"
            "  // ...\n"
            "  return 2;\n"
            "=======\n"
            "export function beta(): number {\n"
            "  // ...\n"
            "  return 22;\n"
            ">>>>>>> REPLACE";
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", diff},
                           {"dry_run", false}};
        bool threw = false;
        std::string msg;
        try {
            const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
            msg = tr.text;
            VZ_CHECK_MSG(!tr.is_error, "ellipsis 2-block patch ok: " + tr.text.substr(0, 300));
        } catch (const std::exception& e) {
            threw = true;
            msg = e.what();
        }
        VZ_CHECK_MSG(!threw, "ellipsis 2-block patch did not throw scope error: " + msg);
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.find("const inserted2 = 2;") != std::string::npos,
                     "first ellipsis block inserted text: " + after);
        VZ_CHECK_MSG(after.find("return 22;") != std::string::npos,
                     "second ellipsis block applied after line-count change: " + after);
        VZ_CHECK_MSG(after.find("const a = 1;") != std::string::npos,
                     "ellipsis kept the skipped body line: " + after);
    }

    // Ellipsis marker must NOT be emitted into the result file (it used to be
    // pushed into the output and repeated on every re-apply).
    {
        const auto file = dir / "ellipsis_marker.ts";
        vztest::write_text(file,
                           "export function keep(): number {\n"
                           "  const x = 1;\n"
                           "  return x;\n"
                           "}\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n"
                                    "export function keep(): number {\n"
                                    "  // ...\n"
                                    "  return x;\n"
                                    "=======\n"
                                    "export function keep(): number {\n"
                                    "  const y = 2;\n"
                                    "  // ...\n"
                                    "  return x;\n"
                                    ">>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "ellipsis marker patch ok: " + tr.text.substr(0, 250));
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.find("// ...") == std::string::npos,
                     "ellipsis marker line not emitted into output: " + after);
        VZ_CHECK_MSG(after.find("const y = 2;") != std::string::npos &&
                         after.find("const x = 1;") != std::string::npos &&
                         after.find("return x;") != std::string::npos,
                     "ellipsis body kept with new line inserted: " + after);
    }

    // Exact `return 1` header must be line-anchored: it must not match inside
    // `return 123` and splice mid-line.
    {
        const auto file = dir / "ellipsis_anchor.ts";
        vztest::write_text(file,
                           "export function calc(n: number): number {\n"
                           "  if (n > 0) return 123;\n"
                           "  return 1;\n"
                           "}\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n"
                                    "return 1\n"
                                    "// ...\n"
                                    "}\n"
                                    "=======\n"
                                    "  return 1;\n"
                                    "// ...\n"
                                    "}\n"
                                    ">>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "ellipsis line-anchored header patch ok: " + tr.text.substr(0, 250));
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.find("return 123;") != std::string::npos,
                     "return 123 untouched (no mid-line splice): " + after);
        VZ_CHECK_MSG(after.find("  return 1;") != std::string::npos, "return 1 line intact");
    }

    // Empty context lines in apply_patch hunks are valid blank lines.
    {
        const auto file = dir / "empty_context.txt";
        vztest::write_text(file, "first\n\nlast\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "*** Update File: empty_context.txt\n"
                                    " first\n"
                                    "\n"
                                    "-last\n"
                                    "+changed\n"
                                    "\\ No newline at end of file\n"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "empty-context Update File patch applied: " + tr.text.substr(0, 250));
        VZ_CHECK_MSG(vztest::read_text(file) == "first\n\nchanged\n",
                     "empty context line preserved: " + vztest::read_text(file));
    }

    // Ellipsis keeps the complete skipped body and consumes the complete
    // prefix/suffix blocks, so closing braces are not duplicated.
    {
        const auto file = dir / "ellipsis_full_blocks.ts";
        vztest::write_text(file,
                           "export function update(): number {\n"
                           "  const first = 1;\n"
                           "  const second = 2;\n"
                           "  const kept = first + second;\n"
                           "  return kept;\n"
                           "  console.log(kept);\n"
                           "}\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n"
                                    "export function update(): number {\n"
                                    "  const first = 1;\n"
                                    "  const second = 2;\n"
                                    "  // ...\n"
                                    "  return kept;\n"
                                    "  console.log(kept);\n"
                                    "}\n"
                                    "=======\n"
                                    "export function update(): number {\n"
                                    "  const first = 1;\n"
                                    "  const second = 2;\n"
                                    "  const added = 3;\n"
                                    "  // ...\n"
                                    "  return kept;\n"
                                    "  console.log(kept);\n"
                                    "}\n"
                                    ">>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "full-block ellipsis patch applied: " + tr.text.substr(0, 250));
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.find("const added = 3;") != std::string::npos &&
                         after.find("const kept = first + second;") != std::string::npos,
                     "ellipsis inserted prefix and kept body once: " + after);
        VZ_CHECK_MSG(after.find("// ...") == std::string::npos,
                     "ellipsis placeholder removed from output: " + after);
        VZ_CHECK_MSG(after.size() - after.find("return kept;") -
                         std::string("return kept;\n  console.log(kept);\n}\n").size() == 0,
                     "ellipsis suffix and closing brace appear once: " + after);
    }

    // A relative-path comment is literal text, never an ellipsis placeholder.
    {
        const auto file = dir / "relative_path.txt";
        vztest::write_text(file, "// ../relative/path\nkeep\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n// ../relative/path\n=======\n"
                                    "// ../../updated/path\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "relative path comment patch applied: " + tr.text.substr(0, 250));
        VZ_CHECK_MSG(vztest::read_text(file) == "// ../../updated/path\nkeep\n",
                     "relative path comment replaced literally: " + vztest::read_text(file));
    }

    // SEARCH/REPLACE delimiters match only complete trimmed lines.
    {
        const auto file = dir / "banner_comment.txt";
        vztest::write_text(file, "// =======\nvalue\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n// =======\nvalue\n=======\n"
                                    "// banner\nchanged\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "banner comment does not terminate SEARCH: " + tr.text.substr(0, 250));
        VZ_CHECK_MSG(vztest::read_text(file) == "// banner\nchanged\n",
                     "banner comment patch applied: " + vztest::read_text(file));
    }

    // :start_line selects the nearest duplicate block rather than the first.
    {
        const auto file = dir / "anchored_duplicate.txt";
        vztest::write_text(file, "same\nmiddle\nsame\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n:start_line:3\n:end_line:3\n-------\n"
                                    "same\n=======\nchosen\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "anchored duplicate patch applied: " + tr.text.substr(0, 250));
        VZ_CHECK_MSG(vztest::read_text(file) == "same\nmiddle\nchosen\n",
                     "start_line selected second duplicate: " + vztest::read_text(file));
    }

    // Headerless Update File hunks work, while multi-file diffs require edits[].
    {
        const auto file = dir / "headerless.txt";
        vztest::write_text(file, "old\nkeep\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "*** Update File: headerless.txt\n-old\n+new\n"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "headerless Update File hunk applied: " + tr.text.substr(0, 250));
        VZ_CHECK_MSG(vztest::read_text(file) == "new\nkeep\n",
                     "headerless hunk replaced its line: " + vztest::read_text(file));
        const json multi = {{"action", "patch"},
                            {"target_path", dir.string()},
                            {"path", file.string()},
                            {"diff", "*** Update File: a.txt\n-old\n+new\n"
                                     "*** Update File: b.txt\n-old\n+new\n"},
                            {"dry_run", true}};
        bool threw = false;
        std::string message;
        try {
            (void)vibezoo::tools::handle_refactor(multi, ctx);
        } catch (const std::exception& e) {
            threw = true;
            message = e.what();
        }
        VZ_CHECK_MSG(threw && message.find("edits[]") != std::string::npos,
                     "multi-file Update File diff rejected with edits[] guidance: " + message);
    }

    // Whole-line matching never splices `return 1` into `return 123`.
    {
        const auto file = dir / "midline.txt";
        vztest::write_text(file, "if (ok) return 123;\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nreturn 1\n=======\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        bool threw = false;
        try {
            (void)vibezoo::tools::handle_refactor(args, ctx);
        } catch (const std::exception&) {
            threw = true;
        }
        VZ_CHECK_MSG(threw, "mid-line-only exact candidate rejected");
        VZ_CHECK_MSG(vztest::read_text(file) == "if (ok) return 123;\n",
                     "mid-line-only candidate leaves source unchanged: " + vztest::read_text(file));
    }

    // A later block can search from the beginning after an earlier edit.
    {
        const auto file = dir / "reverse_order.txt";
        std::string source = "first\n";
        for (int i = 2; i <= 60; ++i) source += "line" + std::to_string(i) + "\n";
        vztest::write_text(file, source);
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nline50\n=======\nchanged50\n>>>>>>> REPLACE\n"
                                    "<<<<<<< SEARCH\nfirst\n=======\nchanged1\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "reverse-order multi-block patch applied: " + tr.text.substr(0, 250));
        const std::string after = vztest::read_text(file);
        VZ_CHECK_MSG(after.rfind("changed1\n", 0) == 0 &&
                         after.find("changed50\n") != std::string::npos,
                     "reverse-order blocks changed both targets: " + after.substr(0, 80));
    }

    // Fuzzy matching starts at the cursor and handles a late target in a large file.
    {
        const auto file = dir / "late_fuzzy.txt";
        std::string source;
        for (int i = 1; i <= 2000; ++i) source += "value" + std::to_string(i) + " = 1;\n";
        vztest::write_text(file, source);
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nvalue1900  =  1;\n=======\n"
                                    "value1900 = 2;\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "late fuzzy patch applied: " + tr.text.substr(0, 250));
        VZ_CHECK_MSG(vztest::read_text(file).find("value1900 = 2;") != std::string::npos,
                     "late fuzzy target rewritten");
    }

    // Multi-line fuzzy windows may contain more candidate lines than SEARCH
    // lines; cost accounting must stay within the SEARCH vector.
    {
        const auto file = dir / "fuzzy_window.txt";
        vztest::write_text(file, "alphaa\nbeta\ngamma\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nalpha\nbeta\n=======\n"
                                    "changed\nbeta\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "multi-line fuzzy window applied: " + tr.text.substr(0, 250));
        VZ_CHECK_MSG(vztest::read_text(file) == "changed\nbeta\ngamma\n",
                     "multi-line fuzzy window preserved trailing line: " + vztest::read_text(file));
    }

    // Very long lines take the bounded fallback instead of quadratic DP.
    {
        const auto file = dir / "long_lines.txt";
        std::string source;
        for (int i = 0; i < 10; ++i) source += std::string(2000, 'a') + "\n";
        vztest::write_text(file, source);
        std::string search;
        for (int i = 0; i < 10; ++i) search += std::string(2000, 'a') + "\n";
        search.back() = 'b';
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n" + search +
                                    "=======\nshort\n>>>>>>> REPLACE"},
                           {"dry_run", true}};
        vztest::Stopwatch sw;
        bool threw = false;
        try {
            (void)vibezoo::tools::handle_refactor(args, ctx);
        } catch (const std::exception&) {
            threw = true;
        }
        VZ_CHECK_MSG(sw.elapsed_ms() < 500, "long-line fuzzy attempt stays under 500ms");
        VZ_CHECK_MSG(threw || sw.elapsed_ms() < 500, "long-line fuzzy attempt terminates safely");
    }

    // Scope identity includes byte ranges, so equal method names in different
    // classes cannot be treated as one scope.
    {
        const auto file = dir / "ellipsis_scope_identity.ts";
        vztest::write_text(file,
                           "class A {\n  render() {\n    return 1;\n  }\n}\n"
                           "class B {\n  render() {\n    return 2;\n  }\n}\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n  render() {\n  // ...\n"
                                    "  render() {\n=======\n  render() {\n  // ...\n"
                                    "  render() {\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        bool threw = false;
        std::string message;
        try {
            (void)vibezoo::tools::handle_refactor(args, ctx);
        } catch (const std::exception& e) {
            threw = true;
            message = e.what();
        }
        VZ_CHECK_MSG(threw && message.find("scope boundary") != std::string::npos,
                     "same-name methods in different scopes rejected: " + message);
    }

    // Exported functions use the declaration inside export_statement as scope.
    {
        const auto file = dir / "ellipsis_export_scope.ts";
        vztest::write_text(file,
                           "export function a() {\n  return 1;\n}\n"
                           "export function b() {\n  return 2;\n}\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nexport function a() {\n  // ...\n"
                                    "export function b() {\n=======\nexport function a() {\n  // ...\n"
                                    "export function b() {\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        bool threw = false;
        std::string message;
        try {
            (void)vibezoo::tools::handle_refactor(args, ctx);
        } catch (const std::exception& e) {
            threw = true;
            message = e.what();
        }
        VZ_CHECK_MSG(threw && message.find("scope boundary") != std::string::npos,
                     "ellipsis across exported functions rejected: " + message);
    }

    // UTF-16 and NUL-containing inputs fail before normalization can corrupt them.
    {
        const auto utf16 = dir / "utf16.txt";
        vztest::write_text(utf16, std::string("\xFF\xFE", 2) + std::string("a\0b\0c\0", 6));
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", utf16.string()},
                           {"diff", "<<<<<<< SEARCH\nabc\n=======\ndef\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        bool threw = false;
        std::string message;
        try {
            (void)vibezoo::tools::handle_refactor(args, ctx);
        } catch (const std::exception& e) {
            threw = true;
            message = e.what();
        }
        VZ_CHECK_MSG(threw && message.find("binary or UTF-16") != std::string::npos,
                     "UTF-16 patch rejected clearly: " + message);
    }

    // Merged edits produce one normalized preview for the final file contents.
    {
        const auto file = dir / "merged_preview.txt";
        vztest::write_text(file, "one\r\ntwo\r\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"edits", json::array({
                               {{"path", file.string()}, {"diff", "<<<<<<< SEARCH\none\n=======\nfirst\n>>>>>>> REPLACE"}},
                               {{"path", file.string()}, {"diff", "<<<<<<< SEARCH\ntwo\n=======\nsecond\n>>>>>>> REPLACE"}}
                           })},
                           {"dry_run", true}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "merged preview patch validated: " + tr.text.substr(0, 250));
        const std::size_t first = tr.text.find("--- a/");
        const std::size_t second = first == std::string::npos ? std::string::npos
                                                              : tr.text.find("--- a/", first + 1);
        VZ_CHECK_MSG(first != std::string::npos && second == std::string::npos,
                     "merged file has exactly one unified preview");
        VZ_CHECK_MSG(tr.text.find("+first") != std::string::npos &&
                         tr.text.find("+second") != std::string::npos &&
                         tr.text.find('\r') == std::string::npos,
                     "single preview contains final merged contents without CR characters");
    }

    // Mixed newline files commit using the majority line-ending style.
    {
        const auto file = dir / "mixed_newlines.txt";
        vztest::write_text(file, "a\r\nb\r\nc\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\nc\n=======\nd\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "mixed-newline patch applied: " + tr.text.substr(0, 200));
        VZ_CHECK_MSG(vztest::read_text(file) == "a\r\nb\r\nd\r\n",
                     "majority CRLF style retained: " + vztest::read_text(file));
    }

    // Reserved keywords and non-JS dollar signs are rejected per grammar.
    {
        const auto py = dir / "keywords.py";
        vztest::write_text(py, "def target():\n    return 1\n");
        for (const std::string name : {"def", "$bad"}) {
            const json args = {{"action", "rename_symbol"},
                               {"target_path", dir.string()},
                               {"symbol", "target"},
                               {"new_name", name},
                               {"file_patterns", "*.py"},
                               {"dry_run", false}};
            bool threw = false;
            try {
                (void)vibezoo::tools::handle_refactor(args, ctx);
            } catch (const std::exception&) {
                threw = true;
            }
            VZ_CHECK_MSG(threw, "Python rename rejects invalid name " + name);
        }
        const auto rs = dir / "keywords.rs";
        vztest::write_text(rs, "fn target() { let x = 1; }\n");
        bool rust_threw = false;
        try {
            (void)vibezoo::tools::handle_refactor(
                {{"action", "rename_symbol"}, {"target_path", dir.string()}, {"symbol", "target"},
                 {"new_name", "match"}, {"file_patterns", "*.rs"}, {"dry_run", false}}, ctx);
        } catch (const std::exception&) {
            rust_threw = true;
        }
        VZ_CHECK_MSG(rust_threw, "Rust rename rejects reserved keyword match");
        bool ts_threw = false;
        try {
            (void)vibezoo::tools::handle_refactor(
                {{"action", "rename_symbol"}, {"target_path", dir.string()}, {"symbol", "target"},
                 {"new_name", "return"}, {"file_patterns", "*.ts"}, {"dry_run", false}}, ctx);
        } catch (const std::exception&) {
            ts_threw = true;
        }
        VZ_CHECK_MSG(ts_threw, "TypeScript rename rejects reserved keyword return");
        const auto ts = dir / "noop.ts";
        vztest::write_text(ts, "const target = 1;\n");
        const json noop = {{"action", "rename_symbol"},
                           {"target_path", dir.string()},
                           {"symbol", "target"},
                           {"new_name", "target"},
                           {"file_patterns", "*.ts"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(noop, ctx);
        VZ_CHECK_MSG(!tr.is_error && tr.text.find("same name") != std::string::npos &&
                         tr.image_mime.empty(),
                     "same-name rename returns clear no-op with empty MIME: " + tr.text);
    }

    // Exact-first keeps a real `// ...` source comment literal.
    {
        const auto file = dir / "literal_ellipsis.txt";
        vztest::write_text(file, "// ...\nkeep\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\n// ...\n=======\n// literal\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "literal ellipsis comment patch applied: " + tr.text.substr(0, 200));
        VZ_CHECK_MSG(vztest::read_text(file) == "// literal\nkeep\n",
                     "literal ellipsis comment replaced without placeholder rules: " + vztest::read_text(file));
    }

    // Ambiguous ellipsis blocks fail closed.
    {
        const auto file = dir / "ellipsis_errors.ts";
        vztest::write_text(file, "function f() {\n  return 1;\n}\n");
        for (const std::string& diff : {
                 "<<<<<<< SEARCH\nfunction f() {\n  // ...\n  // ...\n  return 1;\n=======\n"
                 "function f() {\n  // ...\n>>>>>>> REPLACE",
                 "<<<<<<< SEARCH\nfunction f() {\n  // ...\n  return 1;\n=======\n"
                 "function f() {\n  return 1;\n>>>>>>> REPLACE"}) {
            bool threw = false;
            std::string message;
            try {
                (void)vibezoo::tools::handle_refactor(
                    {{"action", "patch"}, {"target_path", dir.string()}, {"path", file.string()},
                     {"diff", diff}, {"dry_run", false}}, ctx);
            } catch (const std::exception& e) {
                threw = true;
                message = e.what();
            }
            VZ_CHECK_MSG(threw && (message.find("multiple ellipsis") != std::string::npos ||
                                   message.find("matching ellipsis") != std::string::npos),
                         "invalid ellipsis block rejected: " + message);
        }
    }

    // Escaped-marker payloads preserve even-backslash `\\n` sequences.
    {
        const auto file = dir / "escape_parity.txt";
        vztest::write_text(file, "line1\nline2\\nliteral\n");
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", "<<<<<<< SEARCH\\nline2\\\\nliteral\\n=======\\nchanged\\n>>>>>>> REPLACE"},
                           {"dry_run", false}};
        const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "even-backslash escaped diff applied: " + tr.text.substr(0, 200));
        VZ_CHECK_MSG(vztest::read_text(file) == "line1\nchanged\n",
                     "even-backslash sequence stayed literal during matching: " + vztest::read_text(file));
    }

    // A cooperating refactor lock blocks commits while another lock is held.
    {
        const auto file = dir / "locked.txt";
        vztest::write_text(file, "before\n");
        const auto lock_dir = vibezoo::platform::vibezoo_home();
        std::filesystem::create_directories(lock_dir);
        const auto digest = vibezoo::crypto::sha256(
            vibezoo::platform::path_to_utf8(vibezoo::platform::canonical_or_lexical(dir)));
        const std::string key = vibezoo::crypto::hex_encode(digest.data(), digest.size()).substr(0, 12);
        vibezoo::platform::FileLock lock(lock_dir / ("refactor_" + key + ".lock"), 100);
        VZ_CHECK_MSG(lock.acquired(), "test acquired refactor lock");
        bool threw = false;
        try {
            (void)vibezoo::tools::handle_refactor(
                {{"action", "patch"}, {"target_path", dir.string()}, {"path", file.string()},
                 {"diff", "<<<<<<< SEARCH\nbefore\n=======\nafter\n>>>>>>> REPLACE"},
                 {"dry_run", false}}, ctx);
        } catch (const std::exception&) {
            threw = true;
        }
        VZ_CHECK_MSG(threw, "commit rejected while refactor lock is held");
        VZ_CHECK_MSG(vztest::read_text(file) == "before\n", "locked commit left file unchanged");
    }

    {
        const std::filesystem::path config_home = dir / "refactor_config_home";
        const std::filesystem::path workspace = dir / "refactor_config_ws";
        vztest::write_text(config_home / "config.json",
                           R"({"refactor":{"fuzzy_threshold":0.99,"backup_keep_days":1}})");
        const auto file = workspace / "fuzzy.ts";
        vztest::write_text(file, "const alpha = 1;\n");
        const auto rejected = call_tool_with_home(
            config_home, workspace, "vz_refactor",
            {{"action", "patch"}, {"target_path", workspace.string()}, {"path", file.string()},
             {"diff", "<<<<<<< SEARCH\nconst   alpha = 1;\n=======\nconst alpha = 2;\n>>>>>>> REPLACE"},
             {"dry_run", false}});
        VZ_CHECK_MSG(rejected.spawned && rejected.is_error &&
                         rejected.text.find("minimum 0.99") != std::string::npos,
                     "fuzzy_threshold 0.99 rejects a patch accepted by the 0.85 default");
        VZ_CHECK_MSG(vztest::read_text(file) == "const alpha = 1;\n",
                     "rejected high-threshold patch leaves the file unchanged");

        // FIX-025: backups follow VIBEZOO_HOME when set (sandbox isolation),
        // so the retention sweep reads <VIBEZOO_HOME>/.vibezoo-backup.
        const auto old_dir = config_home / ".vibezoo-backup" / "2000-01-01";
        vztest::write_text(old_dir / "old.bak", "old");
        const auto old_time = std::filesystem::file_time_type::clock::now() -
                              std::chrono::hours(24 * 10);
        std::filesystem::last_write_time(old_dir, old_time);
        const auto committed = call_tool_with_home(
            config_home, workspace, "vz_refactor",
            {{"action", "patch"}, {"target_path", workspace.string()}, {"path", file.string()},
             {"diff", "<<<<<<< SEARCH\nconst alpha = 1;\n=======\nconst alpha = 2;\n>>>>>>> REPLACE"},
             {"dry_run", false}});
        VZ_CHECK_MSG(committed.spawned && !committed.is_error,
                     "exact patch commits with backup retention configured");
        VZ_CHECK_MSG(!std::filesystem::exists(old_dir),
                     "successful commit removes backup subdirs older than keep_days");
        bool backup_under_vibezoo_home = false;
        std::error_code backup_ec;
        const auto backup_root = config_home / ".vibezoo-backup";
        for (std::filesystem::recursive_directory_iterator it(backup_root, backup_ec), end;
             !backup_ec && it != end; it.increment(backup_ec)) {
            if (it->is_regular_file(backup_ec) && it->path().filename().string().ends_with(".bak") &&
                it->path().parent_path() != old_dir) {
                backup_under_vibezoo_home = true;
            }
        }
        VZ_CHECK_MSG(backup_under_vibezoo_home,
                     "commit writes its backup under VIBEZOO_HOME/.vibezoo-backup, not the user profile");
        VZ_CHECK_MSG(committed.stderr_text.empty(), "backup cleanup stays silent on stderr");
    }

    // FIX-013: rename_symbol must be scope/shorthand/member aware. Fixture is
    // the Live QA scope.ts file: top-level function + class field + member
    // access + object key + shorthand literal + destructuring shorthand +
    // shadowed inner parameter + external import + template interpolation.
    {
        const auto scope_dir = dir / "rename_scope";
        vztest::write_text(scope_dir / "scope.ts",
                           "export function targetName(): string {\n"
                           "  return \"fn\";\n"
                           "}\n"
                           "export class Box {\n"
                           "  targetName = 42;\n"
                           "  shout(): string {\n"
                           "    return this.targetName + \"\";\n"
                           "  }\n"
                           "}\n"
                           "const obj = { targetName: 42, targetName };\n"
                           "const { targetName } = obj;\n"
                           "function inner(targetName: number): number {\n"
                           "  return targetName + 1;\n"
                           "}\n"
                           "import { targetName } from 'ext-pkg';\n"
                           "const label = `value ${targetName}`;\n"
                           "const kept = { targetName };\n");
        const ToolResult dry = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", scope_dir.string()},
             {"symbol", "targetName"}, {"new_name", "renamedFn"}, {"dry_run", true}}, ctx);
        VZ_CHECK_MSG(!dry.is_error, "scope-aware rename dry_run ok: " + dry.text.substr(0, 300));
        VZ_CHECK_MSG(dry.text.find("skipped 3 member/key occurrences") != std::string::npos,
                     "member/key occurrences skipped with count: " + dry.text.substr(0, 400));
        VZ_CHECK_MSG(dry.text.find("skipped 2 shadowed inner-scope") != std::string::npos,
                     "shadowed inner parameter + usage skipped with count: " + dry.text.substr(0, 400));
        VZ_CHECK_MSG(vztest::read_text(scope_dir / "scope.ts").find("renamedFn") ==
                         std::string::npos,
                     "scope-aware rename dry_run left the file untouched");

        const ToolResult done = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", scope_dir.string()},
             {"symbol", "targetName"}, {"new_name", "renamedFn"}, {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!done.is_error, "scope-aware rename commit ok: " + done.text.substr(0, 300));
        const std::string after = vztest::read_text(scope_dir / "scope.ts");
        VZ_CHECK_MSG(after.find("export function renamedFn(): string") != std::string::npos,
                     "top-level function declaration renamed: " + after);
        VZ_CHECK_MSG(after.find("`value ${renamedFn}`") != std::string::npos,
                     "template ${...} usage renamed: " + after);
        VZ_CHECK_MSG(after.find("const obj = { targetName: 42, targetName: renamedFn };") !=
                         std::string::npos,
                     "object literal shorthand becomes key: value: " + after);
        VZ_CHECK_MSG(after.find("const { targetName: renamedFn } = obj;") != std::string::npos,
                     "destructuring shorthand becomes key: value: " + after);
        VZ_CHECK_MSG(after.find("const kept = { targetName: renamedFn };") != std::string::npos,
                     "second object shorthand becomes key: value: " + after);
        VZ_CHECK_MSG(after.find("function inner(targetName: number): number {\n  return targetName + 1;\n}") !=
                         std::string::npos,
                     "shadowed inner parameter and body remain untouched: " + after);
        VZ_CHECK_MSG(after.find("  targetName = 42;") != std::string::npos &&
                         after.find("return this.targetName + \"\";") != std::string::npos,
                     "class field and this.member access remain untouched: " + after);
        VZ_CHECK_MSG(after.find("import { targetName as renamedFn } from 'ext-pkg';") !=
                         std::string::npos,
                     "external TS import is aliased to keep the imported binding: " + after);
        VZ_CHECK_MSG(after.find("targetName: 42") != std::string::npos,
                     "object literal key preserved: " + after);
    }

    // Python has no import_specifier node: external import names are aliased
    // through the AST shape, member attributes and keyword labels are skipped,
    // and relative imports stay renamable in place.
    {
        const auto import_dir = dir / "rename_import";
        vztest::write_text(import_dir / "mod.py",
                           "from ext_pkg import targetName\n"
                           "from .helpers import targetName as relName\n"
                           "\n"
                           "def use(holder):\n"
                           "    label(targetName=1)\n"
                           "    return targetName(), holder.targetName, relName()\n");
        const ToolResult py = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", import_dir.string()},
             {"symbol", "targetName"}, {"new_name", "renamedFn"}, {"file_patterns", "*.py"},
             {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!py.is_error, "Python rename executes: " + py.text.substr(0, 300));
        const std::string after = vztest::read_text(import_dir / "mod.py");
        VZ_CHECK_MSG(after.find("from ext_pkg import targetName as renamedFn\n") != std::string::npos,
                     "Python external import is aliased, imported name kept: " + after);
        VZ_CHECK_MSG(after.find("return renamedFn(), holder.targetName, relName()") != std::string::npos,
                     "Python call site renamed, member access untouched: " + after);
        VZ_CHECK_MSG(after.find("label(targetName=1)") != std::string::npos,
                     "Python keyword argument label untouched: " + after);
        VZ_CHECK_MSG(after.find("from .helpers import targetName as relName") != std::string::npos,
                     "aliased relative import binding kept (not the imported name): " + after);
        VZ_CHECK_MSG(py.text.find("aliased 1 external import specifier") != std::string::npos,
                     "Python import alias reported: " + py.text.substr(0, 500));
        VZ_CHECK_MSG(py.text.find("skipped 2 member/key occurrences") != std::string::npos,
                     "Python member/key skip count reported: " + py.text.substr(0, 500));
    }

    // Relative TS imports point at a workspace module the same rename pass
    // rewrites, so they rename in place; Go/Rust external imports alias or skip.
    {
        const auto rel_dir = dir / "rename_rel_import";
        vztest::write_text(rel_dir / "dep.ts", "export const targetName = 1;\n");
        vztest::write_text(rel_dir / "main.ts",
                           "import { targetName } from './dep';\n"
                           "console.log(targetName);\n");
        const ToolResult rel = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", rel_dir.string()},
             {"symbol", "targetName"}, {"new_name", "renamedFn"}, {"file_patterns", "*.ts"},
             {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!rel.is_error, "relative import rename ok: " + rel.text.substr(0, 300));
        VZ_CHECK_MSG(vztest::read_text(rel_dir / "main.ts") ==
                         "import { renamedFn } from './dep';\nconsole.log(renamedFn);\n",
                     "relative import renamed in place: " + vztest::read_text(rel_dir / "main.ts"));
    }

    // Every committed rename writes its backup under VIBEZOO_HOME/.vibezoo-backup.
    {
        const auto home_dir = vibezoo::platform::vibezoo_home() / ".vibezoo-backup";
        const auto ws = dir / "rename_backup";
        vztest::write_text(ws / "b.ts", "export const alpha = 1;\nexport const beta = alpha + 1;\n");
        const ToolResult committed = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", ws.string()},
             {"symbol", "alpha"}, {"new_name", "omega"}, {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!committed.is_error, "rename with backup commit ok: " + committed.text.substr(0, 300));
        VZ_CHECK_MSG(committed.text.find(vibezoo::platform::path_to_utf8(home_dir)) != std::string::npos,
                     "rename backup path lives under VIBEZOO_HOME: " + committed.text.substr(0, 500));
        VZ_CHECK_MSG(vztest::read_text(ws / "b.ts") ==
                         "export const omega = 1;\nexport const beta = omega + 1;\n",
                     "rename rewrote declaration and usage: " + vztest::read_text(ws / "b.ts"));
    }

    // FUP-011: rename_symbol lexical scope safety across hoisting, cross-file locals,
    // block scope, arrow/catch/Python assignment, and multi-language keyword checks.
    {
        // (1) Hoisting: parameter foo before top-level function foo() stays untouched.
        const auto hoist_dir = dir / "fup011_hoist";
        vztest::write_text(hoist_dir / "h.ts",
                           "export function g(foo: number) { return foo; }\n"
                           "export function foo() { return 1; }\n"
                           "export const call = foo();\n");
        const auto hoist_res = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", hoist_dir.string()},
             {"symbol", "foo"}, {"new_name", "bar"}, {"dry_run", false}}, ctx);
        const std::string hoist_after = vztest::read_text(hoist_dir / "h.ts");
        VZ_CHECK_MSG(!hoist_res.is_error &&
                         hoist_after.find("g(foo: number) { return foo; }") != std::string::npos &&
                         hoist_after.find("export function bar()") != std::string::npos &&
                         hoist_after.find("bar();") != std::string::npos,
                     "FUP-011 hoisting preserves param shadow: " + hoist_after);

        // (2) Cross-file local pollution: unrelated file with no import is untouched.
        const auto cross_dir = dir / "fup011_cross";
        vztest::write_text(cross_dir / "a.ts", "export function target() { return 1; }\n");
        vztest::write_text(cross_dir / "b.ts",
                           "export function unrelated(target: number) { return target + 1; }\n");
        const auto cross_res = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", cross_dir.string()},
             {"symbol", "target"}, {"new_name", "renamedTarget"}, {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!cross_res.is_error &&
                         vztest::read_text(cross_dir / "a.ts").find("renamedTarget") != std::string::npos &&
                         vztest::read_text(cross_dir / "b.ts") ==
                             "export function unrelated(target: number) { return target + 1; }\n",
                     "FUP-011 cross-file unrelated parameter untouched");

        // (3) Block scope: outer foo() renamed, inner `const foo` preserved.
        const auto blk_dir = dir / "fup011_block";
        vztest::write_text(blk_dir / "blk.ts",
                           "export function foo() { return 1; }\n"
                           "export function run(ok: boolean) {\n"
                           "  foo();\n"
                           "  if (ok) { const foo = 1; return foo; }\n"
                           "  return 0;\n"
                           "}\n");
        const auto blk_res = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", blk_dir.string()},
             {"symbol", "foo"}, {"new_name", "bar"}, {"dry_run", false}}, ctx);
        const std::string blk_after = vztest::read_text(blk_dir / "blk.ts");
        VZ_CHECK_MSG(!blk_res.is_error &&
                         blk_after.find("bar();") != std::string::npos &&
                         blk_after.find("{ const foo = 1; return foo; }") != std::string::npos,
                     "FUP-011 block scope renames outer and keeps inner shadow: " + blk_after);

        // (4) Arrow single-param and catch binding stay untouched.
        const auto shadow_dir = dir / "fup011_shadow";
        vztest::write_text(shadow_dir / "s.ts",
                           "export const foo = 10;\n"
                           "export const f = (foo: number) => foo + 1;\n"
                           "export function c() { try { return foo; } catch (foo) { return foo; } }\n");
        const auto shadow_res = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", shadow_dir.string()},
             {"symbol", "foo"}, {"new_name", "bar"}, {"dry_run", false}}, ctx);
        const std::string shadow_after = vztest::read_text(shadow_dir / "s.ts");
        VZ_CHECK_MSG(!shadow_res.is_error &&
                         shadow_after.find("export const bar = 10;") != std::string::npos &&
                         shadow_after.find("try { return bar; }") != std::string::npos &&
                         shadow_after.find("catch (foo) { return foo; }") != std::string::npos,
                     "FUP-011 arrow/catch shadow preserved: " + shadow_after);

        // (5) Coexisting .rs file does not block TS rename to `match`; uppercase .TS blocks JS keyword.
        const auto kw_dir = dir / "fup011_kw";
        vztest::write_text(kw_dir / "other.rs", "pub fn unrelated() {}\n");
        vztest::write_text(kw_dir / "code.ts", "export const oldSym = 1;\n");
        const auto kw_ok = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", kw_dir.string()},
             {"symbol", "oldSym"}, {"new_name", "match"}, {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!kw_ok.is_error &&
                         vztest::read_text(kw_dir / "code.ts").find("match") != std::string::npos,
                     "FUP-011 coexisting .rs file does not block TS rename to `match`");
        const auto upper_dir = dir / "fup011_upper";
        vztest::write_text(upper_dir / "UPPER.TS", "export const oldSym = 1;\n");
        bool upper_rejected = false;
        try {
            const auto upper_bad = vibezoo::tools::handle_refactor(
                {{"action", "rename_symbol"}, {"target_path", upper_dir.string()},
                 {"symbol", "oldSym"}, {"new_name", "class"}, {"dry_run", false}}, ctx);
            upper_rejected = upper_bad.is_error;
        } catch (const std::exception&) {
            upper_rejected = true;
        }
        VZ_CHECK_MSG(upper_rejected,
                     "FUP-011 uppercase .TS still rejects JS/TS keyword `class`");

        // (6) Python local assignment is a shadowing binding, not the renamed
        // top-level symbol declared in another file.
        const auto py_dir = dir / "fup011_python";
        vztest::write_text(py_dir / "a.py", "def foo():\n    return 1\n");
        vztest::write_text(py_dir / "b.py", "def f():\n    foo = 1\n    return foo\n");
        const auto py_res = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", py_dir.string()},
             {"symbol", "foo"}, {"new_name", "bar"}, {"dry_run", false}}, ctx);
        const std::string py_a = vztest::read_text(py_dir / "a.py");
        const std::string py_b = vztest::read_text(py_dir / "b.py");
        VZ_CHECK_MSG(!py_res.is_error && py_a.find("def bar(") != std::string::npos &&
                         py_a.find("def foo(") == std::string::npos,
                     "FUP-011 Python top-level def renamed: " + py_a);
        VZ_CHECK_MSG(py_b == "def f():\n    foo = 1\n    return foo\n",
                     "FUP-011 Python local assignment `foo = 1` not renamed: " + py_b);

        // (7) A Python symbol may be renamed to a JS/TS keyword such as `let`.
        const auto let_dir = dir / "fup011_let";
        vztest::write_text(let_dir / "mod.py",
                           "def old_name():\n    return 1\n\nresult = old_name()\n");
        const auto let_res = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", let_dir.string()},
             {"symbol", "old_name"}, {"new_name", "let"}, {"dry_run", false}}, ctx);
        const std::string let_after = vztest::read_text(let_dir / "mod.py");
        VZ_CHECK_MSG(!let_res.is_error && let_after.find("def let(") != std::string::npos &&
                         let_after.find("result = let()") != std::string::npos,
                     "FUP-011 Python symbol renamed to JS keyword `let`: " + let_after);
    }

    // FUP-012: fuzzy prefix guard rejects indented and multiline prefix extensions.
    {
        const auto pfile = dir / "fup012_prefix.ts";
        vztest::write_text(pfile, "export function f() {\n  const a = 1;\n    return 123;\n}\n");
        bool r1_rejected = false;
        try {
            const auto r1 = vibezoo::tools::handle_refactor(
                {{"action", "patch"}, {"target_path", dir.string()}, {"path", pfile.string()},
                 {"diff", "<<<<<<< SEARCH\nreturn 1\n=======\nreturn 9\n>>>>>>> REPLACE"},
                 {"dry_run", false}}, ctx);
            r1_rejected = r1.is_error;
        } catch (const std::exception&) {
            r1_rejected = true;
        }
        VZ_CHECK_MSG(r1_rejected, "FUP-012 rejects indented prefix collision return 1 vs return 123;");
        bool r2_rejected = false;
        try {
            const auto r2 = vibezoo::tools::handle_refactor(
                {{"action", "patch"}, {"target_path", dir.string()}, {"path", pfile.string()},
                 {"diff", "<<<<<<< SEARCH\nconst a = 1;\nreturn 1\n=======\nconst a = 2;\nreturn 9\n>>>>>>> REPLACE"},
                 {"dry_run", false}}, ctx);
            r2_rejected = r2.is_error;
        } catch (const std::exception&) {
            r2_rejected = true;
        }
        VZ_CHECK_MSG(r2_rejected, "FUP-012 rejects multiline prefix collision");
    }

    // FUP-029: blank line after *** Update File:, out-of-order block offset shift, Rust use at EOF.
    {
        const auto bfile = dir / "fup029_blank.txt";
        vztest::write_text(bfile, "alpha\nbeta\ngamma\n");
        const auto br = vibezoo::tools::handle_refactor(
            {{"action", "patch"}, {"target_path", dir.string()}, {"path", bfile.string()},
             {"diff", "*** Update File: fup029_blank.txt\n\n@@\n-beta\n+BETA\n"},
             {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!br.is_error && vztest::read_text(bfile) == "alpha\nBETA\ngamma\n",
                     "FUP-029 blank line after *** Update File: handled cleanly");

        const auto ooo = dir / "fup029_ooo.txt";
        vztest::write_text(ooo, "line1\nline2\nline3\nline4\nline5\n");
        const auto or_res = vibezoo::tools::handle_refactor(
            {{"action", "patch"}, {"target_path", dir.string()}, {"path", ooo.string()},
             {"diff", "<<<<<<< SEARCH\nline4\n=======\nLINE4_EXPANDED_12345\n>>>>>>> REPLACE\n"
                      "<<<<<<< SEARCH\nline1\n=======\nL1\n>>>>>>> REPLACE"},
             {"dry_run", false}}, ctx);
        const std::string ooo_after = vztest::read_text(ooo);
        VZ_CHECK_MSG(!or_res.is_error &&
                         ooo_after == "L1\nline2\nline3\nLINE4_EXPANDED_12345\nline5\n",
                     "FUP-029 out-of-order patch blocks shift modified offsets: " + ooo_after);

        const auto rs_dir = dir / "fup029_rust";
        vztest::write_text(rs_dir / "main.rs", "use foo::bar;");
        const auto rs_res = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", rs_dir.string()},
             {"symbol", "foo"}, {"new_name", "baz"}, {"dry_run", false}}, ctx);
        VZ_CHECK_MSG(!rs_res.is_error, "FUP-029 Rust use at EOF without newline handled");
        const std::string rs_after = vztest::read_text(rs_dir / "main.rs");
        // Positive form: `foo` is an external module segment (followed by `::`),
        // so the line must stay verbatim, never becoming `use foo as baz::bar;`.
        VZ_CHECK_MSG(rs_after == "use foo::bar;",
                     "FUP-029 Rust use at EOF keeps the external path verbatim: " + rs_after);
        // Positive form for the binding itself: the final segment is the
        // imported name, so renaming it aliases instead of rewriting the path.
        const auto rs_alias_dir = dir / "fup029_rust_alias";
        vztest::write_text(rs_alias_dir / "lib.rs", "use foo::bar;");
        const auto rs_alias = vibezoo::tools::handle_refactor(
            {{"action", "rename_symbol"}, {"target_path", rs_alias_dir.string()},
             {"symbol", "bar"}, {"new_name", "baz"}, {"dry_run", false}}, ctx);
        const std::string alias_after = vztest::read_text(rs_alias_dir / "lib.rs");
        VZ_CHECK_MSG(!rs_alias.is_error && alias_after == "use foo::bar as baz;",
                     "FUP-029 Rust use binding at EOF aliases to `use foo::bar as baz;`: " +
                         alias_after);
    }
}

// ---------------------------------------------------------------------------
// audit: entropy scanner flags random base64, ignores sha256 hex fixtures
// ---------------------------------------------------------------------------
void suite_audit(const std::filesystem::path& root) {
    const std::filesystem::path dir = root / "audit";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ServerContext ctx;

    {
        const auto leak = dir / "leak.ts";
        vztest::write_text(leak,
                           "const leak = \"kR8mQ2xZ7pL9wN3vB6cY1jH4sT0fA5uE\";\n");
        const json args = {{"action", "file"},
                           {"target_path", dir.string()},
                           {"file_path", leak.string()},
                           {"severity", "high"}};
        const ToolResult tr = vibezoo::tools::handle_audit(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "audit leak file ok");
        VZ_CHECK_MSG(tr.text.find("High-entropy secret candidate") != std::string::npos,
                     "random base64 flagged as high-entropy: " + tr.text.substr(0, 400));
    }

    {
        const auto digest = dir / "digest.ts";
        vztest::write_text(
            digest,
            "const digest = sha256:\"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b"
            "7852b855\";\n");
        const json args = {{"action", "file"},
                           {"target_path", dir.string()},
                           {"file_path", digest.string()},
                           {"severity", "high"}};
        const ToolResult tr = vibezoo::tools::handle_audit(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "audit digest file ok");
        VZ_CHECK_MSG(tr.text.find("No findings at severity `high`") != std::string::npos,
                     "sha256 hex fixture ignored: " + tr.text.substr(0, 400));
    }

    // Planted fake git.exe in the workspace CWD must never be executed. Spawn
    // serve-stdio with PATH pointing at an empty dir and the fake in the CWD:
    // resolution must fail closed with a clean "git unavailable" error and no
    // PLANTED_MARKER.txt anywhere.
    {
        const std::filesystem::path ws = dir / "planted_ws";
        const std::filesystem::path emptybin = dir / "empty_bin";
        std::error_code planted_ec;
        std::filesystem::create_directories(ws, planted_ec);
        std::filesystem::create_directories(emptybin, planted_ec);
        vztest::write_text(ws / "app.ts", "export const planted = 1;\n");
#ifdef _WIN32
        const std::filesystem::path planted_git = ws / "git.exe";
        const std::filesystem::path planted_node = ws / "node.exe";
#else
        const std::filesystem::path planted_git = ws / "git";
        const std::filesystem::path planted_node = ws / "node";
#endif
        std::filesystem::copy_file(std::filesystem::path(VIBEZOO_PLANTED_TOOL_PATH),
                                   planted_git,
                                   std::filesystem::copy_options::overwrite_existing, planted_ec);
        VZ_CHECK_MSG(!planted_ec, "planted git.exe copied into workspace");
        vztest::write_text(planted_node, "not a real binary");
        vztest::EnvOverrides env = {{L"PATH", emptybin.wstring()}};
        std::string spawn_error;
        auto session = vztest::ChildSession::spawn(vztest::exe_path(), {L"serve-stdio"}, ws, env,
                                                   &spawn_error);
        if (!session) {
            VZ_CHECK_MSG(false, "spawn serve-stdio for planted-git test: " + spawn_error);
        } else {
            std::string init_err;
            VZ_CHECK_MSG(vztest::do_initialize(*session, 1, &init_err), "planted-git initialize");
            const vztest::RpcReply r = vztest::tool_call(
                *session, 2, "vz_audit", {{"action", "diff"}, {"target_path", ws.string()}});
            const std::string text = vztest::result_text(r);
            VZ_CHECK_MSG(vztest::result_is_error(r), "planted-git audit diff is an error: " + text);
            VZ_CHECK_MSG(text.find("git unavailable") != std::string::npos,
                         "planted-git error is clean 'git unavailable': " + text.substr(0, 200));
            session->close_stdin();
            long long code = -1;
            session->wait_exit(5000, &code);
        }
        VZ_CHECK_MSG(!std::filesystem::exists(ws / "PLANTED_MARKER.txt", planted_ec),
                     "planted git.exe was NOT executed");
        VZ_CHECK_MSG(!std::filesystem::exists(emptybin / "PLANTED_MARKER.txt", planted_ec),
                     "no marker in empty PATH dir");
    }

    // Subdirectory target in a real git repo: diff paths are repo-root
    // relative, must be combined with the repo root, and a Korean filename
    // (git C-quoted octal path) must parse instead of aborting the audit.
    {
        const std::filesystem::path repo = dir / "subdir_repo";
        const std::filesystem::path sub = repo / "pkg";
        std::error_code sub_ec;
        std::filesystem::create_directories(sub, sub_ec);
        vztest::write_text(sub / "mod.ts", "export function f(): number {\n  return 1;\n}\n");
        vztest::write_text(repo / "root_only.ts", "export const r = 1;\n");
        const std::filesystem::path git =
            vibezoo::platform::path_from_utf8(vibezoo::platform::resolve_executable("git"));
        if (git.empty()) {
            vztest::logf("[unit] audit subdir test skipped: git not on PATH\n");
        } else {
            const std::filesystem::path fake = dir / "fake_git_ok.txt";  // unused
            (void)fake;
            auto run_git = [&](const std::vector<std::wstring>& args) {
                vztest::RunResult r = vztest::run_exe(git, args, repo, 60000);
                return r.exit_code;
            };
            VZ_CHECK(run_git({L"init"}) == 0);
            // Korean filename -> git quotes it as "b/pkg/\355\225...\355..." (octal)
            const std::filesystem::path korean = sub / u8("한글파일.ts");
            vztest::write_text(korean, "export const k = 1;\n");
            run_git({L"add", L"-A"});
            run_git({L"-c", L"user.email=t@e", L"-c", L"user.name=t", L"commit", L"-m", L"v1"});
            vztest::write_text(sub / "mod.ts", "export function f(): number {\n  return 2;\n}\n");
            vztest::write_text(repo / "root_only.ts", "export const r = 2;\n");
            vztest::write_text(korean, "export const k = 2;\n");
            run_git({L"add", L"-A"});

            ServerContext sub_ctx;
            const json args = {{"action", "diff"}, {"target_path", sub.string()}};
            const ToolResult tr = vibezoo::tools::handle_audit(args, sub_ctx);
            VZ_CHECK_MSG(!tr.is_error, "subdir audit diff ok: " + tr.text.substr(0, 300));
            VZ_CHECK_MSG(tr.text.find("Changed source files: 2") != std::string::npos,
                         "subdir diff sees only the 2 files in pkg/: " + tr.text.substr(0, 500));
            VZ_CHECK_MSG(tr.text.find("root_only") == std::string::npos,
                         "root-only file outside subdir target excluded: " + tr.text.substr(0, 500));
            VZ_CHECK_MSG(tr.text.find("mod.ts") != std::string::npos &&
                             tr.text.find(u8("한글파일.ts")) != std::string::npos,
                         "Korean quoted diff path parsed: " + tr.text.substr(0, 800));
        }
    }

    // Diff secret scan is scoped to ADDED lines: a pre-existing secret on an
    // untouched line must not be flagged, a secret on an added line must be.
    {
        const std::filesystem::path repo = dir / "secret_scope_repo";
        std::error_code scope_ec;
        std::filesystem::create_directories(repo, scope_ec);
        vztest::write_text(repo / "creds.ts",
                           "export const oldKey = \"AKIAIOSFODNN7EXAMPLE\";\n"
                           "export function g(): number {\n"
                           "  return 1;\n"
                           "}\n");
        const std::filesystem::path git =
            vibezoo::platform::path_from_utf8(vibezoo::platform::resolve_executable("git"));
        if (git.empty()) {
            vztest::logf("[unit] audit secret-scope test skipped: git not on PATH\n");
        } else {
            vztest::run_exe(git, {L"init"}, repo, 60000);
            vztest::run_exe(git, {L"add", L"-A"}, repo, 60000);
            vztest::run_exe(git, {L"-c", L"user.email=t@e", L"-c", L"user.name=t",
                                  L"commit", L"-m", L"v1"}, repo, 60000);
            vztest::write_text(repo / "creds.ts",
                               "export const oldKey = \"AKIAIOSFODNN7EXAMPLE\";\n"
                               "export function g(): number {\n"
                               "  return 2;\n"
                               "}\n");
            ServerContext repo_ctx;
            const ToolResult no_new = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}}, repo_ctx);
            VZ_CHECK_MSG(!no_new.is_error, "secret-scope diff ok: " + no_new.text.substr(0, 200));
            VZ_CHECK_MSG(no_new.text.find("AWS access key") == std::string::npos,
                         "pre-existing AWS key on untouched line NOT flagged: " +
                             no_new.text.substr(0, 500));
            vztest::write_text(repo / "creds.ts",
                               "export const oldKey = \"AKIAIOSFODNN7EXAMPLE\";\n"
                               "export const newKey = \"AKIAIOSFODNN7EXAMP" "LF\";\n"
                               "export function g(): number {\n"
                               "  return 2;\n"
                               "}\n");
            const ToolResult added = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}}, repo_ctx);
            VZ_CHECK_MSG(!added.is_error, "secret-scope added diff ok: " + added.text.substr(0, 200));
            VZ_CHECK_MSG(added.text.find("AWS access key") != std::string::npos,
                         "new AWS key on added line IS flagged: " + added.text.substr(0, 500));
        }
    }

    // Logical operators are counted once per ==node== (direct && / || token),
    // not by searching the whole binary_expression text: `a && b || c` is two
    // binary_expression nodes (2 operators), so with one `if` the cyclomatic
    // complexity is 1 (base) + 1 (if) + 2 = 4 (used to be double-counted to 5).
    {
        const auto file = dir / "complexity.ts";
        vztest::write_text(file,
                           "export function comb(a: boolean, b: boolean, c: boolean): number {\n"
                           "  if (a && b || c) {\n"
                           "    return 1;\n"
                           "  }\n"
                           "  return 0;\n"
                           "}\n");
        const json args = {{"action", "file"},
                           {"target_path", dir.string()},
                           {"file_path", file.string()}};
        const ToolResult tr = vibezoo::tools::handle_audit(args, ctx);
        VZ_CHECK_MSG(!tr.is_error, "complexity audit ok: " + tr.text.substr(0, 300));
        VZ_CHECK_MSG(tr.text.find("`comb` cyclomatic complexity 4") != std::string::npos,
                     "a && b || c counts 2 logical operators (complexity 4): " +
                         tr.text.substr(0, 600));
    }

    // Strict dotted-quad: a leading-zero octal alias must NOT be treated as a
    // valid IPv4 literal (it either resolves via DNS to a denied range or
    // fails to resolve: blocked either way).
    {
        const vibezoo::web::UrlValidation v = vibezoo::web::validate_url_and_resolve_ip(
            "http://0177.0.0.1/", false);
        VZ_CHECK_MSG(!v.ok, "leading-zero IPv4 literal is not treated as a public host: " +
                                v.error_code + " " + v.error);
        const vibezoo::web::UrlValidation hex_alias =
            vibezoo::web::validate_url_and_resolve_ip("http://0x7f000001/", false);
        VZ_CHECK_MSG(!hex_alias.ok, "hex IPv4 alias blocked: " + hex_alias.error_code);
    }

    // Fuzzy matcher work budget: a large non-matching search returns cleanly
    // (throws "patch block failed") instead of running for minutes.
    {
        const auto file = dir / "big_fuzzy.txt";
        std::string content;
        for (int i = 0; i < 1200; ++i) {
            content += "line " + std::to_string(i) + " = value_" + std::to_string(i) + ";\n";
        }
        vztest::write_text(file, content);
        std::string search;
        for (int i = 0; i < 40; ++i) {
            search += "completely different text " + std::to_string(i) + ";\n";
        }
        std::string diff = "<<<<<<< SEARCH\n" + search + "=======\nreplacement\n>>>>>>> REPLACE";
        const json args = {{"action", "patch"},
                           {"target_path", dir.string()},
                           {"path", file.string()},
                           {"diff", diff},
                           {"dry_run", true}};
        const auto started = std::chrono::steady_clock::now();
        bool failed_cleanly = false;
        try {
            const ToolResult tr = vibezoo::tools::handle_refactor(args, ctx);
            failed_cleanly = tr.is_error || tr.text.find("failed") != std::string::npos;
        } catch (const std::exception&) {
            failed_cleanly = true;
        }
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
        VZ_CHECK_MSG(failed_cleanly, "large non-matching fuzzy search fails cleanly");
        VZ_CHECK_MSG(ms < 10000, "fuzzy budget keeps a large non-match bounded (" +
                                     std::to_string(ms) + " ms)");
    }

    {
        const std::filesystem::path config_home = dir / "audit_config_home";
        const std::filesystem::path workspace = dir / "audit_config_ws";
        vztest::write_text(config_home / "config.json",
                           R"({"audit":{"secret_patterns":[)"
                           R"("corp[_-]?key['\"]?\\s*[:=]"],"entropy_threshold":6.0}})");
        vztest::write_text(workspace / "creds.ts",
                           "export const corp_key = \"visible\";\n"
                           "export const noise = \"kR8mQ2xZ7pL9wN3vB6cY1jH4sT0fA5uE\";\n");
        const auto child = call_tool_with_home(
            config_home, workspace, "vz_audit",
            {{"action", "file"}, {"target_path", workspace.string()},
             {"file_path", (workspace / "creds.ts").string()}, {"severity", "high"}});
        VZ_CHECK_MSG(child.spawned && !child.is_error,
                     "configured audit runs over serve-stdio: " + child.text.substr(0, 300));
        VZ_CHECK_MSG(child.text.find("User secret pattern 1") != std::string::npos,
                     "user secret pattern is merged into the audit scan");
        VZ_CHECK_MSG(child.text.find("High-entropy secret candidate") == std::string::npos,
                     "entropy_threshold override suppresses a default-threshold candidate");
        VZ_CHECK_MSG(child.stderr_text.empty(), "configured audit keeps serve-stdio stderr at 0 bytes");
    }

    // ---- FIX-001/FIX-045: run_linter opt-in gate + extension dispatch ------
    {
        const auto linter_ws = dir / "linter_ws";
        vztest::write_text(linter_ws / "sample.py", "def f():\n    return 1\n");
        const json args = {{"action", "file"},
                           {"target_path", linter_ws.string()},
                           {"file_path", (linter_ws / "sample.py").string()},
                           {"run_linter", true}};
        bool blocked = false;
        try {
            (void)vibezoo::tools::handle_audit(args, ctx);
        } catch (const std::exception& error) {
            blocked = std::string(error.what()).find(
                "run_linter is disabled by default for security; set audit.allow_linter=true") !=
                std::string::npos;
        }
        VZ_CHECK_MSG(blocked, "run_linter=true without audit.allow_linter throws clear ToolError");

        const std::filesystem::path linter_home = dir / "linter_home";
        vztest::write_text(linter_home / "config.json", R"({"audit":{"allow_linter":true}})");
        const auto enabled = call_tool_with_home(
            linter_home, linter_ws, "vz_audit",
            {{"action", "file"},
             {"target_path", linter_ws.string()},
             {"file_path", (linter_ws / "sample.py").string()},
             {"run_linter", true}});
        VZ_CHECK_MSG(enabled.spawned && !enabled.is_error,
                     "allow_linter=true permits run_linter: " + enabled.text.substr(0, 300));
        VZ_CHECK_MSG(enabled.text.find("No linter configured for extension '.py'") != std::string::npos,
                     "non-JS extension returns graceful no-linter message: " +
                         enabled.text.substr(0, 500));
    }

    // ---- FIX-045: file action falls back to target_path when file_path empty
    {
        const auto target_dir = dir / "target_dir";
        vztest::write_text(target_dir / "notes.txt", "plain text\n");
        const ToolResult tr = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", target_dir.string()}}, ctx);
        VZ_CHECK_MSG(!tr.is_error && tr.text.find("Files audited: 1") != std::string::npos,
                     "file action target_path directory audit: " + tr.text.substr(0, 300));
    }

    // ---- FIX-001/FIX-079: new audit settings load + validate ---------------
    {
        const auto path = dir / "audit_keys_config.json";
        vztest::write_text(path,
                           R"({"audit":{"allow_linter":true,"complexity_warn":7,)"
                           R"("complexity_high":20,"max_nesting_depth":6,)"
                           R"("complexity_spike_delta":3}})");
        const auto loaded = vibezoo::settings::load_from_file(path);
        VZ_CHECK_MSG(loaded.audit.allow_linter && loaded.audit.complexity_warn == 7 &&
                         loaded.audit.complexity_high == 20 &&
                         loaded.audit.max_nesting_depth == 6 &&
                         loaded.audit.complexity_spike_delta == 3,
                     "new audit settings load from config.json");
        const auto defaults = vibezoo::settings::default_settings();
        VZ_CHECK_MSG(!defaults.audit.allow_linter && defaults.audit.complexity_warn == 10 &&
                         defaults.audit.complexity_high == 15 &&
                         defaults.audit.max_nesting_depth == 4 &&
                         defaults.audit.complexity_spike_delta == 2,
                     "audit defaults match the spec thresholds");
        const json bad = json::parse(R"({"audit":{"allow_linter":"yes","complexity_warn":0}})");
        VZ_CHECK_MSG(!vibezoo::settings::validate_document(bad).valid,
                     "invalid audit.allow_linter/complexity_warn rejected");
    }

    // ---- FIX-014/FIX-044: non-AST files in diff + directory audits,
    // base_refs, untracked files, no duplicate reports ------------------
    {
        const std::filesystem::path repo = dir / "non_ast_repo";
        std::error_code nac_ec;
        std::filesystem::create_directories(repo, nac_ec);
        const std::filesystem::path git =
            vibezoo::platform::path_from_utf8(vibezoo::platform::resolve_executable("git"));
        if (git.empty()) {
            vztest::logf("[unit] non-AST audit test skipped: git not on PATH\n");
        } else {
            const std::string fake_key = "AKIAIOSFODNN7EXAMPLE";
            const std::string fake_key2 = "AKIAIOSFODNN7EXAMP" "LF";
            vztest::write_text(repo / ".env", "AWS_ACCESS_KEY_ID=" + fake_key + "\n");
            vztest::write_text(repo / "config.json",
                               "{\"aws_access_key_id\": \"" + fake_key + "\"}\n");
            vztest::write_text(repo / "docker-compose.yml",
                               "environment:\n  AWS_ACCESS_KEY_ID: " + fake_key + "\n");
            vztest::write_text(repo / "deploy.sh",
                               "#!/bin/sh\nexport AWS_ACCESS_KEY_ID=" + fake_key + "\n");
            vztest::run_exe(git, {L"init"}, repo, 60000);
            vztest::run_exe(git, {L"add", L"-A"}, repo, 60000);
            vztest::write_text(repo / "untracked.env",
                               "AWS_ACCESS_KEY_ID=" + fake_key2 + "\n");
            ServerContext repo_ctx;
            const ToolResult unborn = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}, {"severity", "high"}},
                repo_ctx);
            VZ_CHECK_MSG(!unborn.is_error,
                         "unborn-HEAD diff audit ok: " + unborn.text.substr(0, 300));
            VZ_CHECK_MSG(unborn.text.find("### .env") != std::string::npos &&
                             unborn.text.find("### config.json") != std::string::npos &&
                             unborn.text.find("### docker-compose.yml") != std::string::npos &&
                             unborn.text.find("### deploy.sh") != std::string::npos,
                         "diff audit scans non-AST staged files: " + unborn.text.substr(0, 900));
            VZ_CHECK_MSG(unborn.text.find("untracked.env") != std::string::npos,
                         "diff audit includes untracked files: " + unborn.text.substr(0, 900));
            const ToolResult directory = vibezoo::tools::handle_audit(
                {{"action", "file"}, {"target_path", repo.string()}, {"severity", "high"}},
                repo_ctx);
            VZ_CHECK_MSG(!directory.is_error &&
                             directory.text.find("Files audited: 5") != std::string::npos,
                         "directory audit walks non-AST files: " + directory.text.substr(0, 600));
            VZ_CHECK_MSG(directory.text.find("### audit/non_ast_repo/.env") != std::string::npos &&
                             directory.text.find("### audit/non_ast_repo/untracked.env") != std::string::npos,
                         "directory audit flags non-AST secrets: " +
                             directory.text.substr(0, 900));

            vztest::run_exe(git,
                            {L"-c", L"user.email=t@e", L"-c", L"user.name=t", L"commit",
                             L"-m", L"v1"},
                            repo, 60000);
            // Staged + unstaged edit on one file must be reported exactly once.
            vztest::write_text(repo / "config.json",
                               "{\"aws_access_key_id\": \"" + fake_key + "\",\"extra\":1}\n");
            vztest::run_exe(git, {L"add", L"config.json"}, repo, 60000);
            vztest::write_text(repo / "config.json",
                               "{\"aws_access_key_id\": \"" + fake_key + "\",\"extra\":2}\n");
            const ToolResult worktree = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}}, repo_ctx);
            VZ_CHECK_MSG(!worktree.is_error,
                         "working-tree diff audit ok: " + worktree.text.substr(0, 300));
            const std::size_t first = worktree.text.find("### config.json");
            VZ_CHECK_MSG(first != std::string::npos &&
                             worktree.text.find("### config.json", first + 1) == std::string::npos,
                         "staged+unstaged file reported once: " + worktree.text.substr(0, 700));
            VZ_CHECK_MSG(worktree.text.find("Changed files audited: 2, findings:") !=
                             std::string::npos,
                         "summary counts audited files: " + worktree.text.substr(0, 700));
            const ToolResult head_ref = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}, {"base_ref", "HEAD"}},
                repo_ctx);
            VZ_CHECK_MSG(!head_ref.is_error && head_ref.text.find("### config.json") != std::string::npos &&
                             head_ref.text.find("AWS access key") != std::string::npos,
                         "base_ref=HEAD returns real findings: " + head_ref.text.substr(0, 700));
            const std::size_t head_first = head_ref.text.find("### config.json");
            VZ_CHECK_MSG(head_first != std::string::npos &&
                             head_ref.text.find("### config.json", head_first + 1) ==
                                 std::string::npos,
                         "base_ref=HEAD has no duplicate reports: " +
                             head_ref.text.substr(0, 700));

            vztest::run_exe(git,
                            {L"-c", L"user.email=t@e", L"-c", L"user.name=t", L"commit",
                             L"-am", L"v2"},
                            repo, 60000);
            vztest::write_text(repo / "config.json",
                               "{\"aws_access_key_id\": \"" + fake_key + "\",\"extra\":3}\n");
            vztest::run_exe(git, {L"add", L"config.json"}, repo, 60000);
            vztest::run_exe(git,
                            {L"-c", L"user.email=t@e", L"-c", L"user.name=t", L"commit",
                             L"-m", L"v3"},
                            repo, 60000);
            const ToolResult previous = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}, {"base_ref", "HEAD~1"}},
                repo_ctx);
            VZ_CHECK_MSG(!previous.is_error &&
                             previous.text.find("Changed files audited: 1, findings:") !=
                                 std::string::npos,
                         "base_ref=HEAD~1 accepted: " + previous.text.substr(0, 600));
            VZ_CHECK_MSG(previous.text.find("### config.json") != std::string::npos &&
                             previous.text.find("AWS access key") != std::string::npos &&
                             previous.text.find("untracked.env") == std::string::npos,
                         "HEAD~1 audits committed HEAD body only: " +
                             previous.text.substr(0, 700));
        }
    }

    // ---- FIX-044: added lines that look like diff headers must not hijack --
    {
        const std::filesystem::path repo = dir / "hijack_repo";
        std::error_code hij_ec;
        std::filesystem::create_directories(repo, hij_ec);
        const std::filesystem::path git =
            vibezoo::platform::path_from_utf8(vibezoo::platform::resolve_executable("git"));
        if (!git.empty()) {
            vztest::write_text(repo / "a.txt", "keep\n");
            vztest::run_exe(git, {L"init"}, repo, 60000);
            vztest::run_exe(git, {L"add", L"-A"}, repo, 60000);
            vztest::run_exe(git,
                            {L"-c", L"user.email=t@e", L"-c", L"user.name=t", L"commit",
                             L"-m", L"v1"},
                            repo, 60000);
            vztest::write_text(repo / "a.txt",
                               "keep\n"
                               "++ foo\n"
                               "@@ -1,1 +1,1 @@\n"
                               "AKIAIOSFODNN7EXAMP" "LF\n");
            ServerContext repo_ctx;
            const ToolResult tr = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}, {"severity", "high"}},
                repo_ctx);
            VZ_CHECK_MSG(!tr.is_error, "hijack diff audit ok: " + tr.text.substr(0, 300));
            VZ_CHECK_MSG(tr.text.find("AWS access key") != std::string::npos,
                         "added '+++'/'@@' lines do not hijack later hunks: " +
                             tr.text.substr(0, 700));
        }
    }

    // ---- FIX-041: vendor patterns, hex calibration, false-positive removal --
    {
        const auto secrets_dir = dir / "secrets";
        const std::string hex64 =
            "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822c" "d15d6c15b0f00a08";
        vztest::write_text(
            secrets_dir / "vendor.ts",
            "export const a = \"github_pat_11ABCDEFG0123456789_abcdefghijklmnopqrstuv\";\n"
            "export const b = \"AIzaSyA1234567890abcdefghijklmnopqrstuvw\";\n"
            "export const c = \"postgres://admin:hunter2@db.example.com/app\";\n"
            "export const d = \"-----BEGIN ENCRYPTED PRIVATE KEY-----\";\n"
            "export const api_key = \"" + hex64 + "\";\n");
        const ToolResult vendor = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", dir.string()},
             {"file_path", (secrets_dir / "vendor.ts").string()}, {"severity", "high"}},
            ctx);
        VZ_CHECK_MSG(!vendor.is_error, "vendor secret audit ok");
        VZ_CHECK_MSG(vendor.text.find("Secret detected: GitHub fine-grained token") != std::string::npos &&
                         vendor.text.find("Secret detected: Google API key") != std::string::npos &&
                         vendor.text.find("Secret detected: Database URI with credentials") !=
                             std::string::npos &&
                         vendor.text.find("Secret detected: PEM private key") != std::string::npos,
                     "vendor secret patterns detected: " + vendor.text.substr(0, 900));
        VZ_CHECK_MSG(vendor.text.find("High-entropy secret candidate (H=") != std::string::npos,
                     "64-char hex key in credential context detected: " +
                         vendor.text.substr(0, 900));

        vztest::write_text(
            secrets_dir / "falsepos.ts",
            "const token = undefined;\n"
            "const secret = get_secret();\n"
            "const password = PasswordField;\n"
            "import { x } from \"components/AuthenticationProvider/index\";\n"
            "const digest = sha256:\"" + hex64 + "\";\n");
        const ToolResult clean = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", dir.string()},
             {"file_path", (secrets_dir / "falsepos.ts").string()}, {"severity", "high"}},
            ctx);
        VZ_CHECK_MSG(!clean.is_error &&
                         clean.text.find("No findings at severity `high`") != std::string::npos,
                     "credential/path false positives removed: " + clean.text.substr(0, 700));

        const std::string other_hex =
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        vztest::write_text(
            secrets_dir / "mixed.ts",
            "export const x = { sha256: \"" + hex64 + "\", api_key: \"" + other_hex + "\" };\n");
        const ToolResult mixed = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", dir.string()},
             {"file_path", (secrets_dir / "mixed.ts").string()}, {"severity", "high"}},
            ctx);
        VZ_CHECK_MSG(!mixed.is_error &&
                         mixed.text.find("High-entropy secret candidate") != std::string::npos,
                     "sha256 label exempts only its adjacent token: " + mixed.text.substr(0, 600));

        std::string huge(1024 * 1024, 'a');
        huge += " AKIAIOSFODNN7EXAMPLE";
        vztest::write_text(secrets_dir / "huge.txt", huge);
        const auto started = std::chrono::steady_clock::now();
        const ToolResult big = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", dir.string()},
             {"file_path", (secrets_dir / "huge.txt").string()}, {"severity", "high"}},
            ctx);
        const long long big_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count();
        VZ_CHECK_MSG(!big.is_error && big.text.find("AWS access key") != std::string::npos,
                     "1 MiB single line scanned without error: " + big.text.substr(0, 400));
        vztest::logf("[unit] audit 1 MiB single-line scan: %lld ms\n", big_ms);
        VZ_CHECK_MSG(big_ms < 2000, "1 MiB single line scan bounded (" +
                                         std::to_string(big_ms) + " ms)");
    }

    // ---- FIX-079: marker word boundaries + CRLF line accuracy --------------
    {
        const auto marker_file = dir / "markers.ts";
        std::string content;
        for (int i = 1; i < 45; ++i) {
            content += "const line" + std::to_string(i) + " = " + std::to_string(i) + ";\r\n";
        }
        content += "// TODO: fix this\r\n";
        content += "// DEBUG mode\r\n";
        content += "// BUGFIX note\r\n";
        vztest::write_text(marker_file, content);
        const ToolResult tr = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", dir.string()},
             {"file_path", marker_file.string()}},
            ctx);
        VZ_CHECK_MSG(!tr.is_error, "CRLF marker audit ok");
        VZ_CHECK_MSG(tr.text.find("L45: Maintenance marker TODO/FIXME/HACK/BUG") !=
                         std::string::npos,
                     "CRLF L45 TODO detected at exactly L45: " + tr.text.substr(0, 500));
        VZ_CHECK_MSG(tr.text.find("L46: Maintenance") == std::string::npos &&
                         tr.text.find("L47: Maintenance") == std::string::npos,
                     "DEBUG/BUGFIX do not fire the marker rule: " + tr.text.substr(0, 500));
    }

    // ---- FIX-079: thresholds come from settings ----------------------------
    {
        const auto threshold_home = dir / "threshold_home";
        const auto threshold_ws = dir / "threshold_ws";
        vztest::write_text(
            threshold_home / "config.json",
            R"({"audit":{"complexity_warn":2,"complexity_high":3,"max_nesting_depth":2}})");
        vztest::write_text(threshold_ws / "branchy.ts",
                           "export function branchy(v: number): number {\n"
                           "  if (v > 1) {\n"
                           "    if (v > 2) {\n"
                           "      if (v > 3) {\n"
                           "        return 1;\n"
                           "      }\n"
                           "    }\n"
                           "  }\n"
                           "  return 0;\n"
                           "}\n");
        const auto child = call_tool_with_home(
            threshold_home, threshold_ws, "vz_audit",
            {{"action", "file"}, {"target_path", threshold_ws.string()},
             {"file_path", (threshold_ws / "branchy.ts").string()}, {"severity", "medium"}});
        VZ_CHECK_MSG(child.spawned && !child.is_error,
                     "threshold audit run ok: " + child.text.substr(0, 200));
        VZ_CHECK_MSG(child.text.find("**high** L1: Function `branchy` cyclomatic complexity 4") !=
                         std::string::npos,
                     "complexity_high=3 promotes complexity 4 to high: " +
                         child.text.substr(0, 600));
        VZ_CHECK_MSG(child.text.find("nesting penalty 1 above depth 2") != std::string::npos,
                     "max_nesting_depth=2 drives the nesting penalty: " +
                         child.text.substr(0, 600));
    }

    // ---- FIX-079: diff findings total is counted after severity filtering ---
    {
        const std::filesystem::path repo = dir / "severity_repo";
        std::error_code sev_ec;
        std::filesystem::create_directories(repo, sev_ec);
        const std::filesystem::path git =
            vibezoo::platform::path_from_utf8(vibezoo::platform::resolve_executable("git"));
        if (!git.empty()) {
            vztest::write_text(repo / "main.ts",
                               "export function a(): number {\n  return 1;\n}\n");
            vztest::run_exe(git, {L"init"}, repo, 60000);
            vztest::run_exe(git, {L"add", L"-A"}, repo, 60000);
            vztest::run_exe(git,
                            {L"-c", L"user.email=t@e", L"-c", L"user.name=t", L"commit",
                             L"-m", L"v1"},
                            repo, 60000);
            vztest::write_text(repo / "main.ts",
                               "export function a(): number {\n  return 2;\n}\n");
            ServerContext repo_ctx;
            const ToolResult tr = vibezoo::tools::handle_audit(
                {{"action", "diff"}, {"target_path", repo.string()}, {"severity", "high"}},
                repo_ctx);
            VZ_CHECK_MSG(!tr.is_error &&
                             tr.text.find("Changed files audited: 1, findings: 0") !=
                                 std::string::npos,
                         "severity-filtered diff summary reports findings: 0: " +
                             tr.text.substr(0, 600));
        }
    }

    // FUP-013: vz_audit(file, target_path="src") must not double-nest ws\src\src.
    {
        const auto fup13 = dir / "fup013_ws";
        vztest::write_text(fup13 / "src" / "app.ts", "export const ok = 1;\n");
        const auto saved_cwd = std::filesystem::current_path(ec);
        std::filesystem::current_path(fup13, ec);
        ServerContext sctx;
        sctx.workspace_root = vibezoo::platform::path_to_utf8(fup13);
        const auto r_dir = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", "src"}}, sctx);
        const auto r_file = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", "src"}, {"file_path", "src/app.ts"}}, sctx);
        std::filesystem::current_path(saved_cwd, ec);
        VZ_CHECK_MSG(!r_dir.is_error && r_dir.text.find("Files audited: 1") != std::string::npos,
                     "FUP-013 target_path=src does not double-nest: " + r_dir.text.substr(0, 300));
        VZ_CHECK_MSG(!r_file.is_error && r_file.text.find("app.ts") != std::string::npos,
                     "FUP-013 target_path=src with file_path=src/app.ts succeeds: " +
                         r_file.text.substr(0, 300));
    }

    // FUP-014 & FUP-031: quoted JSON keys, uppercase AWS_SECRET_ACCESS_KEY, and client_secret.
    {
        const auto sec_dir = dir / "fup014_sec";
        vztest::write_text(sec_dir / "cfg.json",
                           "{\n  \"api_key\": \"xK9mP2vQ7nR4wL8jT3hB6fD1cY5z\"\n}\n");
        vztest::write_text(sec_dir / ".env",
                           "AWS_SECRET_ACCESS_KEY=wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY\n"
                           "client_secret = \"LiveSecret2026_xK9mP2vQ7nR4wL\"\n");
        ServerContext sctx;
        const auto r_json = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", sec_dir.string()}, {"file_path", "cfg.json"}},
            sctx);
        const auto r_env = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", sec_dir.string()}, {"file_path", ".env"}},
            sctx);
        VZ_CHECK_MSG(!r_json.is_error && r_json.text.find("Secret") != std::string::npos,
                     "FUP-014 quoted JSON api_key detected: " + r_json.text.substr(0, 300));
        VZ_CHECK_MSG(!r_env.is_error &&
                         r_env.text.find("AWS secret access key") != std::string::npos,
                     "FUP-014 uppercase AWS_SECRET_ACCESS_KEY detected: " +
                         r_env.text.substr(0, 300));
        VZ_CHECK_MSG(!r_env.is_error && r_env.text.find("LiveSecret") == std::string::npos &&
                         r_env.text.find("L2:") != std::string::npos,
                     "FUP-031 client_secret keyword detected on line 2: " +
                         r_env.text.substr(0, 300));

        // FUP-014 negative cases: placeholder values are never flagged even
        // though the quoted key now reaches the credential scanner.
        vztest::write_text(sec_dir / "placeholder.json",
                           "{\n  \"api_key\": \"YOUR_API_KEY\",\n  \"password\": \"changeme\"\n}\n");
        vztest::write_text(sec_dir / "placeholder.py",
                           "config = {'token': 'YOUR_TOKEN', 'secret': 'changeme'}\n");
        const auto r_ph_json = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", sec_dir.string()},
             {"file_path", "placeholder.json"}},
            sctx);
        const auto r_ph_py = vibezoo::tools::handle_audit(
            {{"action", "file"}, {"target_path", sec_dir.string()},
             {"file_path", "placeholder.py"}},
            sctx);
        VZ_CHECK_MSG(!r_ph_json.is_error && r_ph_json.text.find("Secret") == std::string::npos,
                     "FUP-014 placeholder JSON api_key/password not flagged: " +
                         r_ph_json.text.substr(0, 300));
        VZ_CHECK_MSG(!r_ph_py.is_error && r_ph_py.text.find("Secret") == std::string::npos,
                     "FUP-014 placeholder Python dict not flagged: " + r_ph_py.text.substr(0, 300));
    }

    // FUP-015: non-ACP unicode filenames must not throw std::system_error from
    // narrow path conversions inside is_lockfile / file audit / directory audit.
    {
        const auto uni_dir = dir / "fup015_unicode";
        const std::string uni_name = u8("테스트_日本語_🚀.ts");
        vztest::write_text(uni_dir / uni_name, "export const uni = 1;\n");
        ServerContext sctx;
        bool file_threw = false;
        ToolResult file_res;
        try {
            file_res = vibezoo::tools::handle_audit(
                {{"action", "file"}, {"target_path", uni_dir.string()}, {"file_path", uni_name}},
                sctx);
        } catch (const std::exception&) {
            file_threw = true;
        }
        VZ_CHECK_MSG(!file_threw && !file_res.is_error,
                     "FUP-015 unicode filename file audit does not throw: " +
                         file_res.text.substr(0, 200));
        bool dir_threw = false;
        ToolResult dir_res;
        try {
            dir_res = vibezoo::tools::handle_audit(
                {{"action", "file"}, {"target_path", uni_dir.string()}}, sctx);
        } catch (const std::exception&) {
            dir_threw = true;
        }
        VZ_CHECK_MSG(!dir_threw && !dir_res.is_error &&
                         dir_res.text.find("Files audited: 1") != std::string::npos,
                     "FUP-015 unicode filename directory audit (is_lockfile path) succeeds: " +
                         dir_res.text.substr(0, 300));
    }
}

// ---------------------------------------------------------------------------
// whiteboard: all 9 types validated, bad type/props rejected
// ---------------------------------------------------------------------------
void suite_whiteboard(const std::filesystem::path& root) {
    (void)root;
    // FUP-019: capture_screen_png encodes 3-channel RGB (PNG color type 2, no
    // alpha) and refuses any capture above the 16 MiB cap. png_write_cb and
    // its PngWriteCtx are file-local in platform_win32.cpp, so the cap is
    // asserted on the public capture output; the RGB header fails on the old
    // RGBA (color type 6) encoder.
    {
        std::vector<std::uint8_t> cap;
        if (!vibezoo::platform::capture_screen_png(cap)) {
            logf("[unit] whiteboard: capture_screen_png unavailable (no interactive desktop); "
                 "FUP-019 header check skipped\n");
        } else {
            const std::uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
            const bool sig_ok = cap.size() > 33 && std::memcmp(cap.data(), png_sig, 8) == 0 &&
                                std::memcmp(cap.data() + 12, "IHDR", 4) == 0;
            VZ_CHECK_MSG(sig_ok, "FUP-019 capture_screen_png returns a PNG with IHDR");
            if (sig_ok) {
                VZ_CHECK_MSG(cap[24] == 8 && cap[25] == 2,
                             "FUP-019 capture PNG is 8-bit RGB (color type 2), got bitdepth=" +
                                 std::to_string(cap[24]) +
                                 " colortype=" + std::to_string(cap[25]));
            }
            VZ_CHECK_MSG(cap.size() <= 16u * 1024u * 1024u,
                         "FUP-019 capture PNG stays within the 16 MiB cap (" +
                             std::to_string(cap.size()) + " bytes)");
        }
    }
    ServerContext ctx;
    const json commands = json::array({
        {{"type", "polygon"}, {"props", {{"points", json::array({{0, 0}, {10, 0}, {5, 8}})}}}},
        {{"type", "rect"}, {"props", {{"left", 1}, {"top", 2}, {"width", 3}, {"height", 4}}}},
        {{"type", "circle"}, {"props", {{"radius", 5}}}},
        {{"type", "line"}, {"props", {{"x1", 0}, {"y1", 0}, {"x2", 10}, {"y2", 10}}}},
        {{"type", "text"}, {"props", {{"text", "hello"}}}},
        {{"type", "arrow"}, {"props", {{"x1", 1}, {"y1", 1}, {"x2", 2}, {"y2", 2}}}},
        {{"type", "freehand"},
         {"props", {{"points", json::array({{{"x", 1}, {"y", 2}}, {{"x", 3}, {"y", 4}}})}}}},
        {{"type", "clear"}, {"props", json::object()}},
        {{"type", "image"}, {"props", {{"src", "data:image/png;base64,AAAA"}}}},
    });
    const ToolResult draw = vibezoo::tools::handle_whiteboard(
        {{"action", "draw"}, {"commands", commands.dump()}}, ctx);
    VZ_CHECK_MSG(!draw.is_error, "9-type draw accepted: " + draw.text.substr(0, 300));
    VZ_CHECK_MSG(draw.text.find("Commands: 9") != std::string::npos, "9 commands counted");
    const std::string whiteboard_action =
        "Action: open requested (signal written to the workspace action file; the VS Code "
        "window of this workspace renders it)";
    VZ_CHECK_MSG(draw.text.find(whiteboard_action) != std::string::npos,
                 "draw success explains that the extension renders the signal: " + draw.text);
    VZ_CHECK_MSG(whiteboard_action.size() < 200, "whiteboard action message stays under 200 chars");

    // Workspace scoping: the signal + state go to <VIBEZOO_HOME>/workspaces/<key>/
    // and the key is case/separator insensitive. The legacy home signal from the
    // earlier default draw must stay byte-identical.
    {
        const std::filesystem::path legacy = vibezoo::storage::ipc::whiteboard_action_path();
        std::string legacy_before;
        if (std::filesystem::exists(legacy)) {
            legacy_before = vztest::read_text(legacy);
        }
        ServerContext ws_ctx;
        ws_ctx.workspace_root = "D:/Temp/Ws1";
        const ToolResult ws_draw = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"}, {"commands", "[{\"type\":\"rect\",\"props\":{\"left\":1," 
                                          "\"top\":1,\"width\":2,\"height\":2}}]"}},
            ws_ctx);
        VZ_CHECK_MSG(!ws_draw.is_error, "workspace-scoped draw accepted: " + ws_draw.text);
        VZ_CHECK_MSG(std::filesystem::exists(vibezoo::storage::ipc::whiteboard_action_path(
                         "D:/Temp/Ws1")),
                     "workspace action signal written under workspaces/<key>");
        VZ_CHECK_MSG(std::filesystem::exists(
                         vibezoo::storage::ipc::whiteboard_path("d:\\temp\\WS1\\")),
                     "workspace state path matches case/separator-insensitive key");
        VZ_CHECK_MSG(vztest::read_text(legacy) == legacy_before,
                     "legacy home action signal untouched by workspace-scoped draw");
        const ToolResult ws_read = vibezoo::tools::handle_whiteboard({{"action", "read"}},
                                                                     ws_ctx);
        VZ_CHECK_MSG(!ws_read.is_error && ws_read.text.find("Objects: 1") != std::string::npos,
                     "workspace-scoped read sees the workspace canvas");
    }

    const ToolResult read = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ctx);
    VZ_CHECK_MSG(!read.is_error, "read after draw");
    VZ_CHECK_MSG(read.text.find("Objects: 9") != std::string::npos, "9 objects read back");
    for (const char* type : {"polygon", "rect", "circle", "line", "text", "arrow", "freehand",
                             "clear", "image"}) {
        VZ_CHECK_MSG(read.text.find(type) != std::string::npos,
                     std::string("read lists type ") + type);
    }

    const ToolResult bad_type = vibezoo::tools::handle_whiteboard(
        {{"action", "draw"}, {"commands", "[{\"type\":\"spider\"}]"}}, ctx);
    VZ_CHECK_MSG(bad_type.is_error, "bad type rejected");
    VZ_CHECK_MSG(bad_type.text.find("unsupported type") != std::string::npos,
                 "bad type message: " + bad_type.text);

    const ToolResult bad_props = vibezoo::tools::handle_whiteboard(
        {{"action", "draw"},
         {"commands", "[{\"type\":\"rect\",\"props\":{\"left\":\"abc\"}}]"}},
        ctx);
    VZ_CHECK_MSG(bad_props.is_error &&
                     bad_props.text.find("must be a number") != std::string::npos,
                 "bad props rejected: " + bad_props.text);

    // External image URLs are refused (SSRF read-oracle via the raster readout).
    const ToolResult bad_img = vibezoo::tools::handle_whiteboard(
        {{"action", "draw"},
         {"commands", "[{\"type\":\"image\",\"props\":{\"url\":"
                      "\"https://internal.example/x.png\"}}]"}},
        ctx);
    VZ_CHECK_MSG(bad_img.is_error &&
                     bad_img.text.find("data:image/") != std::string::npos,
                 "external image URL rejected: " + bad_img.text);
    // data:image/ URIs stay accepted (existing 9-type draw covers src).

    // JSON nested inside the commands STRING must be depth-capped before the
    // recursive parse/copy/dump can exhaust the stack.
    {
        std::string deep = "[{\"type\":\"rect\",\"props\":{\"x\":";
        deep += std::string(20000, '[');
        deep += std::string(20000, ']');
        deep += "}}]";
        const ToolResult r =
            vibezoo::tools::handle_whiteboard({{"action", "draw"}, {"commands", deep}}, ctx);
        VZ_CHECK_MSG(r.is_error && r.text.find("nesting depth") != std::string::npos,
                     "20000-deep commands rejected: " + r.text.substr(0, 160));
    }

    // Non-array commands in the IPC canvas must render cleanly, never crash.
    {
        vibezoo::storage::ipc::ordered_json board =
            vibezoo::storage::ipc::ordered_json::object();
        board["commands"] = "not-an-array";
        VZ_CHECK(vibezoo::storage::ipc::write_json_file(
            vibezoo::storage::ipc::whiteboard_path(), board));
        const ToolResult r = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ctx);
        VZ_CHECK_MSG(!r.is_error && r.text.find("no drawing commands") != std::string::npos,
                     "non-array commands read cleanly: " + r.text.substr(0, 160));
    }

    // Raster snapshot state (extension canvasRaster shape): read returns the
    // image as a vision content block with the data URL's mime type.
    {
        vibezoo::vision::RgbImage rgb;
        rgb.width = 64;
        rgb.height = 64;
        rgb.pixels.assign(64u * 64u * 3u, 0);
        for (std::size_t i = 0; i < 64u * 64u; ++i) rgb.pixels[i * 3] = 255;
        std::vector<std::uint8_t> jpeg;
        VZ_CHECK(vibezoo::vision::encode_jpeg(rgb, 85, jpeg) && !jpeg.empty());
        const std::string b64 = vibezoo::crypto::base64_encode(jpeg.data(), jpeg.size());
        vibezoo::storage::ipc::ordered_json state =
            vibezoo::storage::ipc::ordered_json::object();
        state["_source"] = "canvasState";
        state["type"] = "screenshot";
        state["image"] = "data:image/jpeg;base64," + b64;
        state["width"] = 640;
        state["height"] = 480;
        state["timestamp"] = 1700000000000LL;
        VZ_CHECK(vibezoo::storage::ipc::write_json_file(
            vibezoo::storage::ipc::whiteboard_path(), state));
        const ToolResult shot = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ctx);
        VZ_CHECK_MSG(!shot.is_error, "screenshot state read ok: " + shot.text.substr(0, 200));
        VZ_CHECK_MSG(shot.text.find("Canvas: screenshot 640x480") != std::string::npos,
                     "screenshot summary line: " + shot.text.substr(0, 240));
        VZ_CHECK_MSG(shot.image_base64.has_value(), "screenshot read attaches image block");
        VZ_CHECK_MSG(shot.image_mime == "image/jpeg",
                     "jpeg mime from data URL: " + shot.image_mime);
        // Primary vision path: the decoded image lands on disk as a real file.
        const std::filesystem::path latest =
            vibezoo::platform::vibezoo_home() / "whiteboard" / "latest.jpg";
        VZ_CHECK_MSG(shot.text.find("Image file:") != std::string::npos,
                     "read reports the saved image file: " + shot.text.substr(0, 320));
        VZ_CHECK_MSG(std::filesystem::exists(latest),
                     "read saved latest.jpg to vibezoo_home: " + latest.string());
        if (std::filesystem::exists(latest)) {
            VZ_CHECK_MSG(std::filesystem::file_size(latest) == jpeg.size(),
                         "latest.jpg byte count matches the decoded jpeg");
        }
        // base64_decode round-trips and rejects malformed input.
        VZ_CHECK_MSG(vibezoo::crypto::base64_decode(b64) == jpeg,
                     "base64_decode round-trips the jpeg payload");
        VZ_CHECK_MSG(vibezoo::crypto::base64_decode("QUJD").size() == 3 &&
                         vibezoo::crypto::base64_decode("QUJD")[0] == 'A',
                     "base64_decode handles unpadded input");
        VZ_CHECK_MSG(vibezoo::crypto::base64_decode("Q!JD").empty(),
                     "base64_decode rejects invalid characters");
        VZ_CHECK_MSG(vibezoo::crypto::base64_decode("QUJD=RA=").empty(),
                     "base64_decode rejects data after the padding run");
        VZ_CHECK_MSG(vibezoo::crypto::base64_decode("QUJDRA==") == std::vector<std::uint8_t>(
                         {'A', 'B', 'C', 'D'}),
                     "base64_decode handles standard padding");
        VZ_CHECK_MSG(vibezoo::crypto::base64_decode("QUJD RA==") == std::vector<std::uint8_t>(
                         {'A', 'B', 'C', 'D'}),
                     "base64_decode is whitespace tolerant");
        VZ_CHECK_MSG(vibezoo::crypto::base64_decode("=").empty(),
                     "base64_decode rejects a lone padding char");
        if (shot.image_base64) {
            VZ_CHECK_MSG(*shot.image_base64 == b64,
                         "image_base64 is the prefix-stripped payload");
            VZ_CHECK_MSG(shot.image_base64->size() <= 3584u * 1024u,
                         "inline image is under the 3.5 MiB cap");
        }

        const ToolResult no_img = vibezoo::tools::handle_whiteboard(
            {{"action", "read"}, {"include_image", false}}, ctx);
        VZ_CHECK_MSG(!no_img.is_error && !no_img.image_base64.has_value(),
                     "include_image=false returns text only");
        VZ_CHECK_MSG(no_img.text.find("include_image=false") != std::string::npos,
                     "include_image=false is explained in text");

        // PNG data URL keeps its declared mime; undecodable garbage is not saved.
        state["image"] = "data:image/png;base64,QUJD";
        VZ_CHECK(vibezoo::storage::ipc::write_json_file(
            vibezoo::storage::ipc::whiteboard_path(), state));
        const ToolResult png = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ctx);
        VZ_CHECK_MSG(png.image_base64.has_value() && png.image_mime == "image/png" &&
                         *png.image_base64 == "QUJD",
                     "png data URL -> image/png + stripped payload");
        VZ_CHECK_MSG(png.text.find("not saved (decoded payload is not a valid image") !=
                         std::string::npos,
                     "garbage payload explains why no file was saved: " +
                         png.text.substr(0, 320));

        // Oversized base64 is omitted from the image block with a text note.
        state["image"] = "data:image/jpeg;base64," + std::string(3584u * 1024u + 4u, 'A');
        VZ_CHECK(vibezoo::storage::ipc::write_json_file(
            vibezoo::storage::ipc::whiteboard_path(), state));
        const ToolResult big = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ctx);
        VZ_CHECK_MSG(!big.image_base64.has_value(), "oversized image block omitted");
        VZ_CHECK_MSG(big.text.find("exceeds the 3.5 MiB inline cap") != std::string::npos,
                     "oversized omission explained: " + big.text.substr(0, 240));
        VZ_CHECK_MSG(big.text.find("Canvas: screenshot 640x480") != std::string::npos,
                     "oversized read still returns the text summary");
    }

    // ---- wave 3 native regressions (N15): FIX-017/056/057/058/082 ----------
    {
        namespace ipc = vibezoo::storage::ipc;
        using vibezoo::storage::ipc::ordered_json;
        std::error_code ec;
        const std::filesystem::path ws_a_dir = root / "n15_ws_a";
        const std::filesystem::path ws_b_dir = root / "n15_ws_b";
        std::filesystem::create_directories(ws_a_dir, ec);
        std::filesystem::create_directories(ws_b_dir, ec);
        ServerContext ws_a;
        ws_a.workspace_root = vibezoo::platform::path_to_utf8(ws_a_dir);
        ServerContext ws_b;
        ws_b.workspace_root = vibezoo::platform::path_to_utf8(ws_b_dir);

        // FIX-017: workspace-scoped whiteboard artifacts + cross-tool path.
        const std::vector<std::uint8_t> png_a = vztest::solid_png(8, 8, 200, 30, 30);
        const std::vector<std::uint8_t> png_b = vztest::solid_png(8, 8, 30, 30, 200);
        ipc::WhiteboardScreenshot shot_a;
        shot_a.timestamp = 1700000000001LL;
        shot_a.width = 8;
        shot_a.height = 8;
        shot_a.image_base64 = vibezoo::crypto::base64_encode(png_a.data(), png_a.size());
        VZ_CHECK(ipc::write_whiteboard_screenshot(shot_a, ws_a.workspace_root));

        const ToolResult read_a = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ws_a);
        const std::filesystem::path latest_a =
            ipc::whiteboard_dir(ws_a.workspace_root) / "latest.png";
        VZ_CHECK_MSG(!read_a.is_error && read_a.text.find("Image file:") != std::string::npos,
                     "workspace read reports the saved image file: " + read_a.text.substr(0, 300));
        VZ_CHECK_MSG(std::filesystem::exists(latest_a),
                     "latest.png saved under workspaces/<key>/whiteboard: " + latest_a.string());
        VZ_CHECK_MSG(read_a.text.find(vibezoo::platform::path_to_utf8(latest_a)) !=
                         std::string::npos,
                     "read reports the workspace-scoped artifact path");
        VZ_CHECK_MSG(read_a.text.find("legacy shared") == std::string::npos,
                     "no legacy deprecation note for a workspace-scoped read");
        // The exact Image file path feeds vz_inspect_file(analyze) unmodified.
        const ToolResult inspected = vibezoo::tools::handle_inspect_file(
            {{"action", "analyze"},
             {"file_path", vibezoo::platform::path_to_utf8(latest_a)},
             {"ocr", false},
             {"include_image", false}},
            ws_a);
        VZ_CHECK_MSG(!inspected.is_error &&
                         inspected.text.find("SYSTEM_VISION_REPORT_V3") != std::string::npos,
                     "vz_inspect_file(analyze) accepts the whiteboard Image file path: " +
                         inspected.text.substr(0, 300));

        // Second workspace keeps its own artifact directory.
        ipc::WhiteboardScreenshot shot_b;
        shot_b.timestamp = 1700000000002LL;
        shot_b.width = 8;
        shot_b.height = 8;
        shot_b.image_base64 = vibezoo::crypto::base64_encode(png_b.data(), png_b.size());
        VZ_CHECK(ipc::write_whiteboard_screenshot(shot_b, ws_b.workspace_root));
        const ToolResult read_b = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ws_b);
        const std::filesystem::path latest_b =
            ipc::whiteboard_dir(ws_b.workspace_root) / "latest.png";
        VZ_CHECK_MSG(!read_b.is_error && std::filesystem::exists(latest_b),
                     "second workspace saves its own latest.png: " + latest_b.string());
        VZ_CHECK_MSG(ipc::whiteboard_dir(ws_a.workspace_root) !=
                         ipc::whiteboard_dir(ws_b.workspace_root),
                     "two workspace artifact dirs are distinct");
        if (std::filesystem::exists(latest_a) && std::filesystem::exists(latest_b)) {
            VZ_CHECK_MSG(vztest::read_text(latest_a) ==
                             std::string(reinterpret_cast<const char*>(png_a.data()),
                                         png_a.size()) &&
                             vztest::read_text(latest_b) ==
                                 std::string(reinterpret_cast<const char*>(png_b.data()),
                                             png_b.size()),
                         "workspace latest.png files hold their own bytes");
        }

        // No-workspace fallback: legacy shared directory with a deprecation note.
        ServerContext legacy_ctx;
        VZ_CHECK(ipc::write_whiteboard_screenshot(shot_a, ""));
        const ToolResult legacy_read =
            vibezoo::tools::handle_whiteboard({{"action", "read"}}, legacy_ctx);
        VZ_CHECK_MSG(!legacy_read.is_error &&
                         legacy_read.text.find("legacy shared") != std::string::npos,
                     "no-workspace read notes the legacy fallback: " +
                         legacy_read.text.substr(0, 400));
        VZ_CHECK(std::filesystem::exists(vibezoo::platform::vibezoo_home() / "whiteboard" /
                                         "latest.png"));

        // FIX-056: flat command objects normalize with coordinate 0 preserved.
        const ToolResult flat = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"},
             {"commands",
              "[{\"type\":\"rect\",\"left\":0,\"top\":0,\"width\":50,\"height\":50}]"}},
            ws_a);
        VZ_CHECK_MSG(!flat.is_error, "flat rect command accepted: " + flat.text);
        if (const auto state = ipc::read_whiteboard(ws_a.workspace_root);
            state && state->is_object() && (*state)["commands"].is_array() &&
            (*state)["commands"].size() == 1) {
            const ordered_json& props = (*state)["commands"][0]["props"];
            VZ_CHECK_MSG(props.is_object() && props.contains("left") && props["left"] == 0 &&
                             props.contains("top") && props["top"] == 0 &&
                             props["width"] == 50 && props["height"] == 50,
                         "flat rect props promoted with 0 coords preserved: " + props.dump());
        } else {
            VZ_CHECK_MSG(false, "flat draw persisted exactly one command");
        }

        // FIX-056: url+src SSRF bypass closed; svg rejected; one canonical field.
        const ToolResult both_bad = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"},
             {"commands",
              "[{\"type\":\"image\",\"props\":{\"url\":\"data:image/png;base64,AA==\","
              "\"src\":\"http://169.254.169.254/\"}}]"}},
            ws_a);
        VZ_CHECK_MSG(both_bad.is_error,
                     "url+src with external src rejected: " + both_bad.text);
        const ToolResult svg_bad = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"},
             {"commands",
              "[{\"type\":\"image\",\"props\":{\"url\":"
              "\"data:image/svg+xml;base64,PHN2Zz4=\"}}]"}},
            ws_a);
        VZ_CHECK_MSG(svg_bad.is_error && svg_bad.text.find("svg+xml") != std::string::npos,
                     "data:image/svg+xml rejected: " + svg_bad.text);
        const ToolResult flat_image = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"},
             {"commands", "[{\"type\":\"image\",\"url\":\"data:image/png;base64,AA==\"}]"}},
            ws_a);
        VZ_CHECK_MSG(!flat_image.is_error, "flat image url accepted: " + flat_image.text);
        if (const auto state = ipc::read_whiteboard(ws_a.workspace_root);
            state && state->is_object() && (*state)["commands"].is_array() &&
            (*state)["commands"].size() == 1) {
            const ordered_json& props = (*state)["commands"][0]["props"];
            VZ_CHECK_MSG(props.contains("src") && !props.contains("url") &&
                             props["src"] == "data:image/png;base64,AA==",
                         "image url normalized to the single canonical src field: " +
                             props.dump());
        }
        const ToolResult missing_coords = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"}, {"commands", "[{\"type\":\"rect\",\"props\":{}}]"}}, ws_a);
        VZ_CHECK_MSG(missing_coords.is_error &&
                         missing_coords.text.find("missing numeric") != std::string::npos,
                     "rect without coords gets a clear error: " + missing_coords.text);
        const ToolResult missing_line = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"}, {"commands", "[{\"type\":\"line\",\"props\":{\"x1\":0}}]"}},
            ws_a);
        VZ_CHECK_MSG(missing_line.is_error &&
                         missing_line.text.find("x1,y1,x2,y2") != std::string::npos,
                     "line without endpoints gets a clear error: " + missing_line.text);
        const ToolResult freehand_path = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"},
             {"commands",
              "[{\"type\":\"freehand\",\"path\":[{\"x\":0,\"y\":0},{\"x\":5,\"y\":5}]}]"}},
            ws_a);
        VZ_CHECK_MSG(!freehand_path.is_error, "freehand path alias accepted: " + freehand_path.text);
        if (const auto state = ipc::read_whiteboard(ws_a.workspace_root);
            state && (*state)["commands"].is_array() && (*state)["commands"].size() == 1) {
            const ordered_json& props = (*state)["commands"][0]["props"];
            VZ_CHECK_MSG(props.contains("points") && !props.contains("path"),
                         "freehand path normalized to points: " + props.dump());
        }

        // FIX-057: a raster capture never clobbers the commands vector.
        const ToolResult draw_keep = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"},
             {"commands",
              "[{\"type\":\"circle\",\"props\":{\"radius\":10,\"left\":5,\"top\":5}},"
              "{\"type\":\"rect\",\"props\":{\"left\":0,\"top\":0,\"width\":4,\"height\":4}}]"}},
            ws_a);
        VZ_CHECK(!draw_keep.is_error);
        ipc::WhiteboardScreenshot shot_keep;
        shot_keep.timestamp = 1700000000003LL;
        shot_keep.width = 8;
        shot_keep.height = 8;
        shot_keep.image_base64 = shot_a.image_base64;
        VZ_CHECK(ipc::write_whiteboard_screenshot(shot_keep, ws_a.workspace_root));
        if (const auto state = ipc::read_whiteboard(ws_a.workspace_root);
            state && state->is_object()) {
            VZ_CHECK_MSG((*state)["commands"].is_array() && (*state)["commands"].size() == 2,
                         "screenshot capture preserves the full commands vector: " +
                             state->dump().substr(0, 200));
            VZ_CHECK_MSG((*state).contains("raster_base64") &&
                             (*state)["raster_base64"].is_string() &&
                             !(*state)["raster_base64"].get<std::string>().empty(),
                         "raster stored in the separate raster_base64 field");
            VZ_CHECK_MSG((*state).contains("image") && (*state)["image"].is_string(),
                         "legacy image field kept alongside raster_base64");
        } else {
            VZ_CHECK_MSG(false, "whiteboard state readable after capture");
        }
        const ToolResult read_keep = vibezoo::tools::handle_whiteboard({{"action", "read"}}, ws_a);
        VZ_CHECK_MSG(read_keep.text.find("Commands retained: 2") != std::string::npos,
                     "read reports the retained commands: " + read_keep.text.substr(0, 300));

        // FIX-082: Korean text truncation stays valid UTF-8 in describe_shape.
        const ToolResult korean = vibezoo::tools::handle_whiteboard(
            {{"action", "draw"},
             {"commands",
              "[{\"type\":\"text\",\"props\":{\"text\":\"한글 텍스트가 아주 길게 이어지는 "
              "레이블 예시입니다 한글 텍스트가 아주 길게 이어지는 레이블 예시입니다\"}}]"}},
            ws_a);
        VZ_CHECK(!korean.is_error);
        const ToolResult korean_read =
            vibezoo::tools::handle_whiteboard({{"action", "read"}}, ws_a);
        VZ_CHECK_MSG(korean_read.text.find("text=\"") != std::string::npos &&
                         vibezoo::vision::is_valid_utf8(
                             reinterpret_cast<const std::uint8_t*>(korean_read.text.data()),
                             korean_read.text.size()),
                     "describe_shape truncation keeps valid UTF-8");
    }
}

// ---------------------------------------------------------------------------
// ssa: dominant color of a solid red fixture is red-dominant
// ---------------------------------------------------------------------------
void suite_ssa(const std::filesystem::path& root) {
    (void)root;
    const std::vector<std::uint8_t> png = vztest::solid_png(64, 64, 255, 0, 0);
    VZ_CHECK_MSG(png.size() > 100, "PNG fixture generated");
    const vibezoo::vision::ImageProbe probe =
        vibezoo::vision::probe_image_bytes(png.data(), png.size());
    VZ_CHECK_MSG(probe.ok && probe.width == 64 && probe.height == 64,
                 "probe sees 64x64: " + probe.error);

    vibezoo::vision::SsaOptions opts;
    opts.detail = "high";
    opts.file_name = "red.png";
    opts.file_size = png.size();
    const vibezoo::vision::SsaResult res =
        vibezoo::vision::analyze_ssa_v3(png.data(), png.size(), opts);
    VZ_CHECK_MSG(res.ok, "SSA analysis ok: " + res.error);
    VZ_CHECK_MSG(!res.dominant_colors.empty(), "dominant colors present");
    if (!res.dominant_colors.empty()) {
        VZ_CHECK_MSG(res.dominant_colors[0].name == "Red",
                     "largest share is Red (got " + res.dominant_colors[0].name + ")");
        VZ_CHECK_MSG(res.dominant_colors[0].percent >= 24.0,
                     "Red share >= 24% (got " +
                         std::to_string(res.dominant_colors[0].percent) + ")");
    }
    VZ_CHECK_MSG(res.markdown.find("SYSTEM_VISION_REPORT_V3") != std::string::npos,
                 "SSA markdown carries SYSTEM_VISION_REPORT_V3");

    {
        const std::filesystem::path config_home = root / "inspect_config_home";
        const std::filesystem::path workspace = root / "inspect_config_ws";
        vztest::write_text(config_home / "config.json",
                           R"({"inspect":{"tesseract_path":"relative\\missing.exe",)"
                           R"("pdftotext_path":"relative\\missing-pdftotext.exe",)"
                           R"("ocr_lang_default":"kor"}})");
        const auto image = workspace / "red.png";
        const std::string png_bytes(reinterpret_cast<const char*>(png.data()), png.size());
        VZ_CHECK(vibezoo::platform::atomic_write_text(image, png_bytes));
        const auto inspected = call_tool_with_home(
            config_home, workspace, "vz_inspect_file",
            {{"action", "analyze"}, {"file_path", image.string()}, {"ocr", true},
             {"include_image", false}});
        VZ_CHECK_MSG(inspected.spawned && !inspected.is_error,
                     "inspect runs with configured OCR executable setting");
        VZ_CHECK_MSG(inspected.text.find("configured tesseract_path must be an absolute path") !=
                         std::string::npos,
                     "invalid configured tesseract path is reported instead of PATH fallback");
        const auto pdf = workspace / "bad.pdf";
        vztest::write_text(pdf, "%PDF-1.4\n");
        const auto pdf_result = call_tool_with_home(
            config_home, workspace, "vz_inspect_file",
            {{"action", "analyze"}, {"file_path", pdf.string()}});
        VZ_CHECK_MSG(pdf_result.text.find("configured pdftotext_path must be an absolute path") !=
                         std::string::npos,
                     "invalid configured pdftotext path is reported instead of PATH fallback");
        VZ_CHECK_MSG(inspected.stderr_text.empty(), "inspect config failure keeps stderr empty");
    }

    // ---- wave 3 native regressions (N15): FIX-058/059/060/061/062/063/082 --
    {
        namespace fs = std::filesystem;
        auto to_png = [](const std::uint8_t* pixels, int w, int h, int channels) {
            int len = 0;
            unsigned char* mem =
                stbi_write_png_to_mem(pixels, w * channels, w, h, channels, &len);
            std::vector<std::uint8_t> out;
            if (mem != nullptr && len > 0) out.assign(mem, mem + len);
            if (mem != nullptr) std::free(mem);
            return out;
        };
        const fs::path ws = root / "n15_ssa_ws";
        std::error_code ec;
        fs::create_directories(ws, ec);
        ServerContext sctx;
        sctx.workspace_root = vibezoo::platform::path_to_utf8(ws);
        const std::vector<std::uint8_t> small_png = vztest::solid_png(16, 16, 200, 60, 60);
        const std::string small_png_bytes(reinterpret_cast<const char*>(small_png.data()),
                                          small_png.size());

        // FIX-059: WebP magic gets the actionable message + inline base64.
        const std::vector<std::uint8_t> webp = {
            'R', 'I', 'F', 'F', 0x1A, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' ',
            0x0E, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        const vibezoo::vision::ImageProbe webp_probe =
            vibezoo::vision::probe_image_bytes(webp.data(), webp.size());
        VZ_CHECK_MSG(!webp_probe.ok && webp_probe.code == "webp_unsupported",
                     "WebP magic classified as webp_unsupported: " + webp_probe.code);
        VZ_CHECK_MSG(webp_probe.error.find("WebP decoding is not built into the native binary") !=
                             std::string::npos &&
                         webp_probe.error.find("corrupt") == std::string::npos,
                     "WebP message is actionable: " + webp_probe.error);
        VZ_CHECK(vibezoo::platform::atomic_write_text(
            ws / "pic.webp", std::string_view(reinterpret_cast<const char*>(webp.data()),
                                              webp.size())));
        const ToolResult webp_res = vibezoo::tools::handle_inspect_file(
            {{"action", "analyze"}, {"file_path", "pic.webp"}, {"ocr", false}}, sctx);
        VZ_CHECK_MSG(!webp_res.is_error &&
                         webp_res.text.find("WebP decoding is not built into the native binary") !=
                             std::string::npos,
                     "FUP-033 inspect_file WebP with include_image=true returns ok + actionable message: " +
                         webp_res.text.substr(0, 300));
        VZ_CHECK_MSG(webp_res.image_base64.has_value() && webp_res.image_mime == "image/webp",
                     "include_image=true attaches the original WebP base64");
        const ToolResult webp_no_img = vibezoo::tools::handle_inspect_file(
            {{"action", "analyze"}, {"file_path", "pic.webp"}, {"ocr", false},
             {"include_image", false}}, sctx);
        VZ_CHECK_MSG(webp_no_img.is_error,
                     "FUP-033 WebP with include_image=false still returns is_error=true");

        // FUP-018: Median-Cut percentages must be divided by the sampled pixel
        // count (<= 10,000), not the full image pixel count: a 640x480 solid
        // image reported ~3% instead of 100%. The assertion is scoped to the
        // Dominant Colors section so Color Composition/LBP percentages cannot
        // satisfy it.
        {
            const std::vector<std::uint8_t> big_red = vztest::solid_png(640, 480, 210, 30, 30);
            vibezoo::vision::SsaOptions big_opts;
            big_opts.detail = "high";
            const vibezoo::vision::SsaResult big =
                vibezoo::vision::analyze_ssa_v3(big_red.data(), big_red.size(), big_opts);
            VZ_CHECK_MSG(big.ok, "FUP-018 640x480 solid SSA fixture ok: " + big.error);
            const std::string heading = "### Dominant Colors (Median Cut)";
            const std::size_t h = big.markdown.find(heading);
            VZ_CHECK_MSG(h != std::string::npos, "FUP-018 SSA report has the Median Cut section");
            if (h != std::string::npos) {
                const std::size_t entry_begin = big.markdown.find("\n- ", h);
                const std::size_t entry_end =
                    entry_begin == std::string::npos ? std::string::npos
                                                     : big.markdown.find('\n', entry_begin + 1);
                const std::string top_entry =
                    entry_begin == std::string::npos
                        ? std::string()
                        : big.markdown.substr(entry_begin + 1, entry_end == std::string::npos
                                                                   ? std::string::npos
                                                                   : entry_end - entry_begin - 1);
                VZ_CHECK_MSG(top_entry.size() > 4 &&
                                 top_entry.compare(top_entry.size() - 4, 4, "100%") == 0,
                             "FUP-018 640x480 solid reports 100% in Dominant Colors: " + top_entry);
            }
        }

        // FIX-060 (a): circular hue mean for red straddling 0/360 deg.
        {
            const int W = 40, H = 20;
            std::vector<std::uint8_t> rgb(static_cast<std::size_t>(W) * H * 3);
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const std::size_t i = (static_cast<std::size_t>(y) * W + x) * 3;
                    if (x < W / 2) {
                        rgb[i] = 255;
                        rgb[i + 1] = 5;
                        rgb[i + 2] = 0;
                    } else {
                        rgb[i] = 255;
                        rgb[i + 1] = 0;
                        rgb[i + 2] = 5;
                    }
                }
            }
            const std::vector<std::uint8_t> hue_png =
                to_png(rgb.data(), W, H, 3);
            VZ_CHECK(!hue_png.empty());
            vibezoo::vision::SsaOptions hopts;
            hopts.detail = "high";
            const vibezoo::vision::SsaResult hres =
                vibezoo::vision::analyze_ssa_v3(hue_png.data(), hue_png.size(), hopts);
            VZ_CHECK_MSG(hres.ok, "SSA hue fixture ok: " + hres.error);
            double mean_hue = -999.0;
            const std::string hue_key = "- Mean hue: ";
            const std::size_t hue_pos = hres.markdown.find(hue_key);
            if (hue_pos != std::string::npos) {
                mean_hue = std::strtod(hres.markdown.c_str() + hue_pos + hue_key.size(), nullptr);
            }
            double hue_delta = std::fabs(mean_hue);
            if (hue_delta > 180.0) hue_delta = 360.0 - hue_delta;
            VZ_CHECK_MSG(hue_delta <= 5.0,
                         "circular mean hue ~0 deg for 355+5 red (got " +
                             std::to_string(mean_hue) + ")");
            VZ_CHECK_MSG(hres.markdown.find("Red(S)") != std::string::npos ||
                             hres.markdown.find("Red(R)") != std::string::npos,
                         "grid cells classify the straddling red as Red");
            VZ_CHECK_MSG(hres.analysis_width == W && hres.analysis_height == H,
                         "small source is not upscaled (analysis " +
                             std::to_string(hres.analysis_width) + "x" +
                             std::to_string(hres.analysis_height) + ")");
        }

        // FIX-060 (b): transparent PNG composites onto white, no garbage RGB.
        {
            std::vector<std::uint8_t> rgba(16u * 16u * 4u, 0);
            const std::vector<std::uint8_t> alpha_png = to_png(rgba.data(), 16, 16, 4);
            VZ_CHECK(!alpha_png.empty());
            vibezoo::vision::SsaOptions aopts;
            aopts.detail = "high";
            const vibezoo::vision::SsaResult ares =
                vibezoo::vision::analyze_ssa_v3(alpha_png.data(), alpha_png.size(), aopts);
            VZ_CHECK_MSG(ares.ok, "SSA alpha fixture ok: " + ares.error);
            VZ_CHECK_MSG(!ares.dominant_colors.empty() &&
                             ares.dominant_colors[0].name == "White",
                         "fully transparent PNG composites to White (got " +
                             (ares.dominant_colors.empty() ? std::string("none")
                                                           : ares.dominant_colors[0].name) +
                             ")");
        }

        // FIX-060 (c): median-cut buckets sorted by pixel count (yellow first).
        {
            const int W = 100, H = 100;
            std::vector<std::uint8_t> rgb(static_cast<std::size_t>(W) * H * 3);
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const std::size_t i = (static_cast<std::size_t>(y) * W + x) * 3;
                    const bool yellow = y < 80;
                    rgb[i] = yellow ? 255 : 0;
                    rgb[i + 1] = yellow ? 255 : 0;
                    rgb[i + 2] = 0;
                }
            }
            const std::vector<std::uint8_t> yb_png = to_png(rgb.data(), W, H, 3);
            vibezoo::vision::SsaOptions yopts;
            yopts.detail = "high";
            const vibezoo::vision::SsaResult yres =
                vibezoo::vision::analyze_ssa_v3(yb_png.data(), yb_png.size(), yopts);
            VZ_CHECK_MSG(yres.ok, "SSA median-cut fixture ok: " + yres.error);
            const std::string marker = "### Dominant Colors (Median Cut)\n";
            const std::size_t mpos = yres.markdown.find(marker);
            std::string first_bucket;
            if (mpos != std::string::npos) {
                const std::size_t line = yres.markdown.find("- ", mpos + marker.size());
                if (line != std::string::npos) first_bucket = yres.markdown.substr(line, 16);
            }
            VZ_CHECK_MSG(first_bucket.rfind("- Yellow", 0) == 0,
                         "median-cut 1st bucket is Yellow: " + first_bucket);
        }

        // FIX-058: strict ocr_lang allowlist (UNC / traversal / separators).
        VZ_CHECK(vibezoo::platform::atomic_write_text(ws / "korean_receipt.png", small_png_bytes));
        VZ_CHECK_MSG(vibezoo::tools::resolve_ocr_lang("auto", ws / "korean_receipt.png") == "kor",
                     "auto + korean filename selects kor");
        VZ_CHECK_MSG(vibezoo::tools::resolve_ocr_lang("", fs::path("korean_receipt.png")) == "kor",
                     "empty lang + korean filename selects kor");
        VZ_CHECK_MSG(vibezoo::tools::resolve_ocr_lang("auto", fs::path("photo.png")) == "eng",
                     "auto + unknown filename falls back to eng");
        VZ_CHECK_MSG(vibezoo::tools::resolve_ocr_lang("auto", fs::path("menu_japanese.jpg")) ==
                         "jpn",
                     "auto + japanese filename selects jpn");
        VZ_CHECK_MSG(vibezoo::tools::resolve_ocr_lang("auto", fs::path("doc_chinese.png")) ==
                         "chi_sim",
                     "auto + chinese filename selects chi_sim");
        VZ_CHECK_MSG(vibezoo::settings::default_settings().inspect.ocr_lang_default == "auto",
                     "InspectSettings.ocr_lang_default defaults to auto");
        for (const char* bad_lang :
             {"\\\\10.0.0.1\\share\\a", "../eng", "eng;calc", "eng kor", "eng/x"}) {
            bool rejected = false;
            try {
                (void)vibezoo::tools::resolve_ocr_lang(bad_lang, ws / "korean_receipt.png");
            } catch (const std::exception& e) {
                rejected = std::string(e.what()).find("invalid ocr_lang") != std::string::npos;
            }
            VZ_CHECK_MSG(rejected, std::string("resolve_ocr_lang rejects '") + bad_lang + "'");
        }
        const vibezoo::vision::OcrResult bad_ocr =
            vibezoo::vision::run_ocr(ws / "korean_receipt.png", "\\\\10.0.0.1\\share\\a");
        VZ_CHECK_MSG(!bad_ocr.ok && bad_ocr.error == "invalid ocr_lang",
                     "run_ocr rejects UNC lang instantly: " + bad_ocr.error);
        const ToolResult bad_lang_res = vibezoo::tools::handle_inspect_file(
            {{"action", "analyze"},
             {"file_path", "korean_receipt.png"},
             {"ocr_lang", "../eng"},
             {"include_image", false}},
            sctx);
        VZ_CHECK_MSG(bad_lang_res.is_error &&
                         bad_lang_res.text.find("invalid ocr_lang") != std::string::npos,
                     "inspect_file rejects '../eng' immediately: " +
                         bad_lang_res.text.substr(0, 200));

        // FIX-062: UTF-16LE text classified as text + relative path resolution.
        const fs::path utf16_file = ws / "notes_utf16.txt";
        std::string utf16_bytes;
        utf16_bytes.push_back(static_cast<char>(0xFF));
        utf16_bytes.push_back(static_cast<char>(0xFE));
        for (const char c : std::string("hello utf16\n")) {
            utf16_bytes.push_back(c);
            utf16_bytes.push_back('\0');
        }
        VZ_CHECK(vibezoo::platform::atomic_write_text(utf16_file, utf16_bytes));
        const ToolResult utf16_res = vibezoo::tools::handle_inspect_file(
            {{"action", "analyze"}, {"file_path", "notes_utf16.txt"}, {"ocr", false}}, sctx);
        VZ_CHECK_MSG(!utf16_res.is_error &&
                         utf16_res.text.find("- Type: text") != std::string::npos &&
                         utf16_res.text.find("- Encoding: utf-16le") != std::string::npos &&
                         utf16_res.text.find("hello utf16") != std::string::npos,
                     "UTF-16LE text file classified and decoded: " +
                         utf16_res.text.substr(0, 200));
        vztest::set_env(L"VIBEZOO_WORKSPACE_ROOT", ws.wstring());
        ServerContext env_ctx;
        const ToolResult rel_res = vibezoo::tools::handle_inspect_file(
            {{"action", "analyze"}, {"file_path", "notes_utf16.txt"}, {"ocr", false}}, env_ctx);
        vztest::set_env(L"VIBEZOO_WORKSPACE_ROOT", std::nullopt);
        VZ_CHECK_MSG(!rel_res.is_error &&
                         rel_res.text.find("File Analysis: notes_utf16.txt") != std::string::npos,
                     "relative file_path resolves against VIBEZOO_WORKSPACE_ROOT, not cwd: " +
                         rel_res.text.substr(0, 200));

        // FIX-063: PDF failure returns is_error=true with guidance.
        vztest::write_text(ws / "broken.pdf", "%PDF-1.4\n");
        const ToolResult pdf_res = vibezoo::tools::handle_inspect_file(
            {{"action", "analyze"}, {"file_path", "broken.pdf"}}, sctx);
        VZ_CHECK_MSG(pdf_res.is_error &&
                         pdf_res.text.find("Guidance:") != std::string::npos,
                     "PDF extraction failure returns is_error=true: " +
                         pdf_res.text.substr(0, 240));

        // FIX-082: list_uploads escapes | and ` in the Markdown table.
        {
            vibezoo::storage::ipc::DzSession session;
            session.started_at = 1700000000000LL;
            session.action = "upload";
            vibezoo::storage::ipc::UploadRecord rec;
            rec.file_path = vibezoo::platform::path_to_utf8(ws / "a|b`.txt");
            rec.file_name = "a|b`.txt";
            rec.size = 5;
            rec.mime_type = "text/plain";
            rec.timestamp = 1700000000000LL;
            session.last_upload = rec;
            session.history.push_back(rec);
            VZ_CHECK(vibezoo::storage::ipc::write_dz_session(session, sctx.workspace_root));
            const ToolResult listed =
                vibezoo::tools::handle_inspect_file({{"action", "list_uploads"}}, sctx);
            VZ_CHECK_MSG(!listed.is_error &&
                             listed.text.find("a\\|b\\`.txt") != std::string::npos,
                         "list_uploads escapes | and ` in the table: " +
                             listed.text.substr(0, 400));
            VZ_CHECK_MSG(listed.text.find("a|b`.txt") == std::string::npos,
                         "unescaped pipe filename does not break the table");
        }
        // Locked dz_session update preserves existing history.
        {
            const bool wrote = vibezoo::storage::ipc::update_dz_session(
                sctx.workspace_root, [](vibezoo::storage::ipc::DzSession& s) {
                    if (s.started_at <= 0) s.started_at = 7;
                    s.action = "dropzone_open";
                });
            const auto after = vibezoo::storage::ipc::read_dz_session(sctx.workspace_root);
            VZ_CHECK_MSG(wrote && after && after->action == "dropzone_open" &&
                             after->history.size() == 1,
                         "update_dz_session keeps existing history");
        }

        // FIX-061: DOCX tables, mc:Fallback, aux parts, surrogates, zip bomb.
        {
            auto make_docx =
                [](const fs::path& out_path,
                   const std::vector<std::pair<std::string, std::string>>& entries) -> bool {
                mz_zip_archive zip{};
                if (mz_zip_writer_init_heap(&zip, 0, 0) == MZ_FALSE) return false;
                bool ok = true;
                for (const auto& e : entries) {
                    if (mz_zip_writer_add_mem(&zip, e.first.c_str(), e.second.data(),
                                              e.second.size(),
                                              static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION)) ==
                        MZ_FALSE) {
                        ok = false;
                        break;
                    }
                }
                void* buf = nullptr;
                size_t len = 0;
                if (ok && mz_zip_writer_finalize_heap_archive(&zip, &buf, &len) == MZ_FALSE) {
                    ok = false;
                }
                if (ok) {
                    ok = vibezoo::platform::atomic_write_text(
                        out_path, std::string_view(static_cast<const char*>(buf), len));
                }
                if (buf != nullptr) mz_free(buf);
                mz_zip_writer_end(&zip);
                return ok;
            };
            const std::string document_xml =
                "<?xml version=\"1.0\"?><w:document><w:body>"
                "<w:p><w:r><w:t>Hello body</w:t></w:r></w:p>"
                "<w:tbl>"
                "<w:tr><w:tc><w:p><w:r><w:t>cell1</w:t></w:r></w:p></w:tc>"
                "<w:tc><w:p/></w:tc>"
                "<w:tc><w:p><w:r><w:t>cell3</w:t></w:r></w:p></w:tc></w:tr>"
                "<w:tr><w:tc><w:p/></w:tc>"
                "<w:tc><w:p><w:r><w:t>second</w:t></w:r></w:p></w:tc></w:tr>"
                "</w:tbl>"
                "<mc:AlternateContent><mc:Choice><w:p><w:r><w:t>VECTOR_CHOICE</w:t></w:r></w:p>"
                "</mc:Choice><mc:Fallback><w:p><w:r><w:t>FALLBACK_SKIP</w:t></w:r></w:p>"
                "</mc:Fallback></mc:AlternateContent>"
                "<w:p><w:r><w:t>&#xD800;ok</w:t></w:r></w:p>"
                "</w:body></w:document>";
            const bool made = make_docx(
                ws / "sample.docx",
                {{"word/document.xml", document_xml},
                 {"word/header1.xml",
                  "<w:hdr><w:p><w:r><w:t>Header text</w:t></w:r></w:p></w:hdr>"},
                 {"word/footer1.xml",
                  "<w:ftr><w:p><w:r><w:t>Footer text</w:t></w:r></w:p></w:ftr>"},
                 {"word/footnotes.xml",
                  "<w:footnotes><w:p><w:r><w:t>Footnote text</w:t></w:r></w:p></w:footnotes>"},
                 {"word/comments.xml",
                  "<w:comments><w:p><w:r><w:t>Comment text</w:t></w:r></w:p></w:comments>"}});
            VZ_CHECK_MSG(made, "DOCX fixture built");
            const vibezoo::vision::DocExtractResult doc =
                vibezoo::vision::extract_docx(ws / "sample.docx");
            VZ_CHECK_MSG(doc.ok, "DOCX extracted: " + doc.error);
            VZ_CHECK_MSG(doc.text.find("| cell1 |  | cell3 |") != std::string::npos,
                         "table row keeps the empty middle cell: " + doc.text);
            VZ_CHECK_MSG(doc.text.find("|  | second |") != std::string::npos,
                         "empty leading cell keeps its own row: " + doc.text);
            VZ_CHECK_MSG(doc.text.find("VECTOR_CHOICE") != std::string::npos &&
                             doc.text.find("FALLBACK_SKIP") == std::string::npos,
                         "mc:Fallback subtree skipped (Choice kept once): " + doc.text);
            VZ_CHECK_MSG(doc.text.find("Header text") != std::string::npos &&
                             doc.text.find("Footer text") != std::string::npos &&
                             doc.text.find("Footnote text") != std::string::npos &&
                             doc.text.find("Comment text") != std::string::npos,
                         "header/footer/footnotes/comments extracted: " + doc.text);
            VZ_CHECK_MSG(doc.text.find("\xEF\xBF\xBD") != std::string::npos &&
                             vibezoo::vision::is_valid_utf8(
                                 reinterpret_cast<const std::uint8_t*>(doc.text.data()),
                                 doc.text.size()),
                         "surrogate entity replaced with U+FFFD (valid UTF-8)");
            VZ_CHECK_MSG(vibezoo::vision::decode_xml_entities("&#xD800;") == "\xEF\xBF\xBD",
                         "decode_xml_entities maps a lone surrogate to U+FFFD");

            // Zip bomb: 65 MiB of 'a' in word/document.xml.
            const std::string bomb_doc(65u * 1024u * 1024u, 'a');
            const bool made_bomb =
                make_docx(ws / "bomb.docx", {{"word/document.xml", bomb_doc}});
            VZ_CHECK_MSG(made_bomb, "zip bomb fixture built");
            const vibezoo::vision::DocExtractResult bomb =
                vibezoo::vision::extract_docx(ws / "bomb.docx");
            VZ_CHECK_MSG(!bomb.ok && bomb.error.find("exceeds") != std::string::npos,
                         "65 MiB document.xml rejected by the cap: " + bomb.error);

            // Spoofed header: central/local sizes claim 1000 bytes while the
            // deflate stream inflates 65 MiB; must fail fast without OOM.
            std::string spoofed = vztest::read_text(ws / "bomb.docx");
            auto patch_le32 = [](std::string& z, std::size_t pos, std::uint32_t v) {
                z[pos] = static_cast<char>(v & 0xFF);
                z[pos + 1] = static_cast<char>((v >> 8) & 0xFF);
                z[pos + 2] = static_cast<char>((v >> 16) & 0xFF);
                z[pos + 3] = static_cast<char>((v >> 24) & 0xFF);
            };
            for (std::size_t p = 0; p + 28 <= spoofed.size(); ++p) {
                if (std::memcmp(spoofed.data() + p, "PK\x01\x02", 4) == 0) {
                    patch_le32(spoofed, p + 24, 1000);
                    break;
                }
            }
            for (std::size_t p = 0; p + 26 <= spoofed.size(); ++p) {
                if (std::memcmp(spoofed.data() + p, "PK\x03\x04", 4) == 0) {
                    patch_le32(spoofed, p + 22, 1000);
                    break;
                }
            }
            VZ_CHECK(vibezoo::platform::atomic_write_text(ws / "spoofed.docx", spoofed));
            const vibezoo::vision::DocExtractResult spoof =
                vibezoo::vision::extract_docx(ws / "spoofed.docx");
            VZ_CHECK_MSG(!spoof.ok,
                         "spoofed zip bomb rejected without OOM: " + spoof.error);
        }
    }
}

// ---------------------------------------------------------------------------
// html_markdown: script/style stripped, headings/lists converted
// ---------------------------------------------------------------------------
void suite_html_markdown(const std::filesystem::path& root) {
    (void)root;
    const std::string html =
        "<html><head><script>alert('pwn')</script><style>p{color:red}</style>"
        "<title>Doc Title</title></head><body>"
        "<nav>Skip Nav</nav>"
        "<h1>Title Here</h1>"
        "<ul><li>Item One</li><li>Item Two</li></ul>"
        "<p>Hello &amp; World</p>"
        "<footer>Footer Noise</footer>"
        "</body></html>";
    const std::string md = vibezoo::web::html_to_markdown(html, 50000);
    VZ_CHECK_MSG(md.find("alert('pwn')") == std::string::npos, "script stripped");
    VZ_CHECK_MSG(md.find("color:red") == std::string::npos, "style stripped");
    VZ_CHECK_MSG(md.find("Skip Nav") == std::string::npos, "nav stripped");
    VZ_CHECK_MSG(md.find("Footer Noise") == std::string::npos, "footer stripped");
    VZ_CHECK_MSG(md.find("# Title Here") != std::string::npos,
                 "h1 -> '# Title Here': " + md.substr(0, 300));
    VZ_CHECK_MSG(md.find("- Item One") != std::string::npos, "li -> '- Item One'");
    VZ_CHECK_MSG(md.find("- Item Two") != std::string::npos, "li -> '- Item Two'");
    VZ_CHECK_MSG(md.find("Hello & World") != std::string::npos, "entity decoded");

    const std::string plain = vibezoo::web::strip_html_tags("<b>bold</b> text");
    VZ_CHECK(plain.find("bold") != std::string::npos);
    VZ_CHECK(plain.find("<b>") == std::string::npos);
    VZ_CHECK(vibezoo::web::decode_html_entities("&lt;a&gt;") == "<a>");

    // E: entity decoding must be O(n), not O(n^2) on a 1 MB '&' flood.
    {
        std::string pathological(1024 * 1024, '&');
        pathological += 'X';
        vztest::Stopwatch sw;
        const std::string decoded = vibezoo::vision::decode_xml_entities(pathological);
        const long long ms = sw.elapsed_ms();
        VZ_CHECK_MSG(decoded.size() == pathological.size(),
                     "1 MB '&' flood preserved byte-for-byte");
        VZ_CHECK_MSG(decoded.back() == 'X', "trailing X preserved");
        VZ_CHECK_MSG(ms < 100, "1 MB '&' flood decoded in < 100 ms (got " +
                                   std::to_string(ms) + " ms)");
        logf("[html_markdown] 1 MB entity flood: %lld ms\n", ms);
    }

    {
        const std::string fixture =
            "<html><body>"
            "<div class=\"result\"><h2><a class=\"result__a\" "
            "href=\"//duckduckgo.com/l/?uddg=https%3A%2F%2Fexample.com%2Fa\">Alpha &amp; One</a>"
            "</h2><a class=\"result__snippet\">First <b>snippet</b></a></div>"
            "<div class=\"result\"><h2><a class=\"result__a\" "
            "href=\"https://example.com/b\">Beta</a></h2>"
            "<a class=\"result__snippet\">Second snippet</a></div>"
            "</body></html>";
        const auto hits = vibezoo::tools::parse_html_scrape(
            fixture, {".result", ".result__a", ".result__a", ".result__snippet"}, 5);
        VZ_CHECK_MSG(hits.size() == 2, "html_scrape extracts two DDG-style results");
        if (hits.size() == 2) {
            VZ_CHECK_MSG(hits[0].title == "Alpha & One" && hits[0].url == "https://example.com/a" &&
                             hits[0].snippet == "First snippet",
                         "html_scrape decodes title, DDG link, and nested snippet text");
            VZ_CHECK_MSG(hits[1].title == "Beta" && hits[1].snippet == "Second snippet",
                         "html_scrape extracts the second result");
        }
    }
    {
        const std::string fixture =
            "<main><article class=\"hit\"><a class=\"title\" href=\"/one\">One</a>"
            "<span class=\"desc\">Desc 1</span></article></main>";
        const auto hits = vibezoo::tools::parse_html_scrape(
            fixture, {"main .hit", ".title", ".title", ".desc"}, 5);
        VZ_CHECK_MSG(hits.size() == 1 && hits[0].title == "One" &&
                         hits[0].snippet == "Desc 1",
                     "html_scrape supports class and descendant selectors");
    }
    {
        const json nested = {{"data", {{"items", json::array({
                                   {{"title", "One"}, {"url", "https://one.example"}, {"description", "First"}},
                                   {{"title", "Two"}, {"url", "https://two.example"}, {"description", "Second"}},
                               })}}}};
        const auto hits = vibezoo::tools::parse_json_api_results(
            nested, {"data.items", "title", "url", "description"}, 5);
        VZ_CHECK_MSG(hits.size() == 2 && hits[0].title == "One" && hits[1].url == "https://two.example",
                     "json_api extracts nested result arrays through dot-paths");
        const json single = {{"data", {{"item", {{"title", "Single"}, {"url", "https://single.example"},
                                                  {"description", "Only"}}}}}};
        const auto one = vibezoo::tools::parse_json_api_results(
            single, {"data.item", "title", "url", "description"}, 5);
        VZ_CHECK_MSG(one.size() == 1 && one[0].title == "Single" && one[0].snippet == "Only",
                     "json_api treats an object results_path as one hit");
    }

    {
        const std::string flood(200000, '&');
        vztest::Stopwatch sw;
        const std::string decoded = vibezoo::web::decode_html_entities(flood);
        const long long ms = sw.elapsed_ms();
        VZ_CHECK(decoded == flood);
        VZ_CHECK_MSG(ms < 200, "200k '&' decode < 200 ms (got " + std::to_string(ms) + " ms)");
        logf("[html_markdown] 200k web entity flood: %lld ms\n", ms);
    }

    {
        const std::string escaped = vibezoo::web::html_to_markdown(
            "<script>var s = \"<script>don't\";</script><p>VISIBLE</p>", 50000);
        VZ_CHECK_MSG(escaped.find("VISIBLE") != std::string::npos,
                     "RAWTEXT string containing <script> and apostrophe keeps following body: " + escaped);
    }

    {
        std::string malformed;
        malformed.reserve(150000);
        for (int k = 0; k < 50000; ++k) malformed += "<a ";
        vztest::Stopwatch sw;
        const std::string parsed = vibezoo::web::html_to_markdown(malformed, 50000);
        const long long ms = sw.elapsed_ms();
        (void)parsed;
        VZ_CHECK_MSG(ms < 50, "50k unterminated <a tags parse < 50 ms (got " + std::to_string(ms) + " ms)");
        logf("[html_markdown] unterminated tag flood: %lld ms\n", ms);
    }

    {
        const std::string replacement = vibezoo::web::html_to_markdown("<p>&#55296;</p>", 50000);
        VZ_CHECK_MSG(replacement.find("\xEF\xBF\xBD") != std::string::npos,
                     "surrogate numeric entity becomes U+FFFD");
        VZ_CHECK_MSG(vibezoo::web::decode_html_entities("&#1114112;").find("\xEF\xBF\xBD") !=
                         std::string::npos,
                     "out-of-range numeric entity becomes U+FFFD");
        VZ_CHECK_MSG(vibezoo::web::html_to_markdown("A\x80\xC0\xC1\xF5\xFE\xFF") == "A",
                     "orphan and illegal UTF-8 bytes are removed");
    }

    {
        bool truncated = false;
        std::string korean;
        for (int k = 0; k < 8; ++k) korean += "\xED\x95\x9C";
        const std::string valid = vibezoo::web::html_to_markdown("<p>" + korean + "</p>", 4, &truncated);
        VZ_CHECK_MSG(truncated, "Korean truncation reports out_truncated");
        VZ_CHECK_MSG(valid == "\xED\x95\x9C", "Korean truncation keeps a complete UTF-8 sequence: " + valid);
    }

    {
        const std::string table = vibezoo::web::html_to_markdown(
            "<table><tr><th>H1<th>H2<tr><td>A|B<br>C<td>D</table>", 50000);
        VZ_CHECK_MSG(table.find("| H1 | H2 |") != std::string::npos,
                     "unclosed header cells auto-close: " + table);
        VZ_CHECK_MSG(table.find("| A\\|B C | D |") != std::string::npos,
                     "unclosed row/cell auto-close, pipe escape, and br space: " + table);
        const std::string nested = vibezoo::web::html_to_markdown(
            "<table><tr><td>outer<table><tr><td>inner</table>end</table>", 50000);
        VZ_CHECK_MSG(nested.find("| inner |") != std::string::npos &&
                         nested.find("| outerend |") != std::string::npos,
                     "nested table preserves its row and the outer cell: " + nested);
    }

    {
        const std::string code = vibezoo::web::html_to_markdown(
            "<pre>before ``` after</pre><pre/>", 50000);
        VZ_CHECK_MSG(code == "````\nbefore ``` after\n````",
                     "pre block uses a longer fence and respects self-closing pre: " + code);
    }

    {
        VZ_CHECK(vibezoo::web::strip_html_tags("<b>hel</b>lo") == "hello");
        VZ_CHECK(vibezoo::web::strip_html_tags("<p>one</p><p>two<br>three</p>") == "one two three");
        VZ_CHECK(vibezoo::web::strip_html_tags("a<script>bad <b>body</b></script>b") == "ab");
        VZ_CHECK(vibezoo::web::strip_html_tags("a<!-- hidden -->b") == "ab");
    }

    {
        const std::string title_page = "<title>Reserved Title</title><p>" + std::string(1000, 'x') + "</p>";
        const std::string titled = vibezoo::web::html_to_markdown(title_page, 128);
        VZ_CHECK_MSG(titled.find("# Reserved Title") != std::string::npos,
                     "long body reserves room for the document title: " + titled.substr(0, 160));
    }

    {
        const std::string entities = vibezoo::web::html_to_markdown(
            "<p>&AMP;|&NBSP;|&eacute;|&shy;|&plusmn;|&le;|&ge;|&divide;|&sect;|"
            "&#128;|&#130;|&#150;|&#159;</p>", 50000);
        VZ_CHECK_MSG(entities.find("&| |é|\xC2\xAD|±|≤|≥|÷|§|€|‚|–|Ÿ") != std::string::npos,
                     "case-insensitive HTML5 and Windows-1252 C1 entities decode: " + entities);
    }

    {
        const std::string links = vibezoo::web::html_to_markdown(
            "<p><a href=\"https://example.test/a(b)\">x</a><a href=\"https://empty.test\"></a>"
            "<strong/>tail</p><li>orphan</li>", 50000);
        VZ_CHECK_MSG(links.find("[x](https://example.test/a(b\\))") != std::string::npos,
                     "href parentheses are escaped: " + links);
        VZ_CHECK_MSG(links.find("[") != std::string::npos && links.find("[") == links.rfind("["),
                     "empty link does not leak an orphan bracket: " + links);
        VZ_CHECK_MSG(links.find("tail") != std::string::npos, "self-closing strong does not swallow text");
        VZ_CHECK_MSG(links.find("orphan") != std::string::npos, "orphan li keeps its text");
    }

    // FUP-002: cross-context malformed anchor/table HTML must not UB pop_back.
    // Same-context empty anchors must drop their '[' without leaking an orphan bracket.
    {
        const char* const cross_context[] = {
            "<a href=\"https://x\"><table><tr><td></a></td></tr></table>",
            "<table><tr><td><a href=\"https://x\"></td></tr></table></a>",
            "<table><tr><td><a href=\"https://x\"></td><td></a></td></tr></table>",
        };
        for (const char* sample : cross_context) {
            const std::string md_anchor = vibezoo::web::html_to_markdown(sample, 4096);
            VZ_CHECK_MSG(vibezoo::vision::is_valid_utf8(
                             reinterpret_cast<const std::uint8_t*>(md_anchor.data()),
                             md_anchor.size()),
                         std::string("FUP-002 cross-context malformed anchor completes safely: ") +
                             sample);
        }
        const std::string md_empty =
            vibezoo::web::html_to_markdown("<a href=\"https://x\"></a>", 4096);
        VZ_CHECK_MSG(md_empty.find('[') == std::string::npos,
                     "FUP-002 same-context empty anchor has no orphan '[': " + md_empty);
    }

    // FUP-016: unclosed attribute quote must not swallow <script> or following content.
    {
        const std::string md_quote = vibezoo::web::html_to_markdown(
            "<img alt=\"unclosed><script>alert(1)</script><p>ok</p>", 4096);
        VZ_CHECK_MSG(md_quote.find("alert(1)") == std::string::npos &&
                         md_quote.find("ok") != std::string::npos,
                     "FUP-016 unclosed quote does not disable script stripping: " + md_quote);
    }

    // FUP-016 adjudication: a quote that CLOSES inside the 16 KiB window must not
    // memoize no_gt_after past the quote-open position, else an inner <script>
    // is treated as text and its payload leaks verbatim.
    {
        std::string closed_quote = "<img alt=\"><script>evil()</script>\"";
        closed_quote.append(16400, 'A');
        closed_quote += "<p>Safe</p>";
        const std::string md_closed = vibezoo::web::html_to_markdown(closed_quote, 32768);
        VZ_CHECK_MSG(md_closed.find("evil()") == std::string::npos &&
                         md_closed.find("Safe") != std::string::npos,
                     "FUP-016 closed quote does not leak inner script: " +
                         md_closed.substr(0, 200));
        const std::string stripped = vibezoo::web::strip_html_tags(closed_quote);
        VZ_CHECK_MSG(stripped.find("evil()") == std::string::npos,
                     "FUP-016 closed quote strip_html_tags leak: " + stripped.substr(0, 200));
    }

    // FUP-016 extras: <style> bodies and HTML comments are stripped, and a
    // 100,000-'<' run completes in bounded linear time.
    {
        const std::string style_page =
            "<p>alpha</p><style>body{display:none}</style><!--secret--><p>Safe</p>";
        const std::string md_style = vibezoo::web::html_to_markdown(style_page, 4096);
        VZ_CHECK_MSG(md_style.find("display:none") == std::string::npos &&
                         md_style.find("secret") == std::string::npos &&
                         md_style.find("Safe") != std::string::npos,
                     "FUP-016 style body and comment stripped by html_to_markdown: " + md_style);
        const std::string stripped_style = vibezoo::web::strip_html_tags(style_page);
        VZ_CHECK_MSG(stripped_style.find("display:none") == std::string::npos &&
                         stripped_style.find("secret") == std::string::npos &&
                         stripped_style.find("Safe") != std::string::npos,
                     "FUP-016 style body and comment stripped by strip_html_tags: " +
                         stripped_style);

        const std::string brackets(100000, '<');
        vztest::Stopwatch sw;
        const std::string md_brackets = vibezoo::web::html_to_markdown(brackets, 65536);
        const std::string stripped_brackets = vibezoo::web::strip_html_tags(brackets);
        const long long ms = sw.elapsed_ms();
        VZ_CHECK_MSG(ms < 5000,
                     "FUP-016 100,000 '<' characters complete in bounded time (" +
                         std::to_string(ms) + " ms)");
        VZ_CHECK_MSG(vibezoo::vision::is_valid_utf8(
                         reinterpret_cast<const std::uint8_t*>(md_brackets.data()),
                         md_brackets.size()) &&
                         vibezoo::vision::is_valid_utf8(
                             reinterpret_cast<const std::uint8_t*>(stripped_brackets.data()),
                             stripped_brackets.size()),
                     "FUP-016 100,000 '<' output stays valid UTF-8");
    }

    // FUP-034: unclosed table flushed and blank <title> does not emit "# \n\n".
    {
        const std::string md_tbl = vibezoo::web::html_to_markdown("<table><tr><td>A<td>B", 4096);
        VZ_CHECK_MSG(md_tbl.find("A") != std::string::npos && md_tbl.find("B") != std::string::npos,
                     "FUP-034 unclosed table is flushed: " + md_tbl);
        const std::string md_title = vibezoo::web::html_to_markdown("<title>   </title><p>Hi</p>", 4096);
        VZ_CHECK_MSG(md_title.find("# ") == std::string::npos && md_title.find("Hi") != std::string::npos,
                     "FUP-034 blank title emits no empty heading: " + md_title);
    }
}

// ---------------------------------------------------------------------------
// http_ssrf: validate_url_and_resolve_ip deny/allow matrix
// ---------------------------------------------------------------------------
void suite_http_ssrf(const std::filesystem::path& root) {
    (void)root;
    const char* const denied[] = {"http://127.0.0.1/",     "http://10.0.0.1/",
                                  "http://192.168.1.1/",   "http://169.254.169.254/",
                                  "http://[::1]/",         "http://172.16.0.1/"};
    for (const char* url : denied) {
        const vibezoo::web::UrlValidation v =
            vibezoo::web::validate_url_and_resolve_ip(url, false);
        VZ_CHECK_MSG(!v.ok, std::string("denied: ") + url + " (" + v.error_code + ")");
    }
    const vibezoo::web::UrlValidation allowed =
        vibezoo::web::validate_url_and_resolve_ip("http://93.184.216.34/", false);
    VZ_CHECK_MSG(allowed.ok, "public IP allowed: " + allowed.error);
    const vibezoo::web::UrlValidation file_url =
        vibezoo::web::validate_url_and_resolve_ip("file:///etc/passwd", false);
    VZ_CHECK_MSG(!file_url.ok, "file:// scheme denied");

    {
        vibezoo::settings::WebEngine engine;
        engine.name = "json";
        engine.type = "json_api";
        engine.method = "POST";
        engine.url = "https://example.com/search?q={query}&n={max_results}";
        engine.headers = {{"Authorization", "Bearer {env:VIBEZOO_TEST_MISSING_ENV_7F31}"}};
        engine.body = {{"q", "{query}"}, {"num", "{max_results}"}};
        vibezoo::web::HttpRequest request;
        std::string error;
        const bool prepared = vibezoo::tools::prepare_json_api_request(
            engine, "hello world", 7, request, error);
        VZ_CHECK_MSG(!prepared && error.find("VIBEZOO_TEST_MISSING_ENV_7F31") != std::string::npos,
                     "unresolved env placeholder skips engine with env name only");
        engine.headers = {{"X-Test", "ok"}};
        error.clear();
        const bool ok = vibezoo::tools::prepare_json_api_request(
            engine, "hello world", 7, request, error);
        VZ_CHECK_MSG(ok && request.url == "https://example.com/search?q=hello%20world&n=7" &&
                         request.body.find("hello world") != std::string::npos,
                     "json_api expands query/max_results placeholders");
    }
    {
        vibezoo::settings::WebEngine engine;
        engine.name = "local";
        engine.type = "json_api";
        engine.url = "http://127.0.0.1/x";
        std::string error;
        VZ_CHECK_MSG(!vibezoo::tools::validate_engine_url(engine, "q", 5, error) &&
                         error.find("ssrf") != std::string::npos,
                     "configured loopback engine URL is rejected before fetch");
        engine.url = "file:///x";
        error.clear();
        VZ_CHECK_MSG(!vibezoo::tools::validate_engine_url(engine, "q", 5, error) &&
                         error.find("scheme") != std::string::npos,
                     "configured file: engine URL is rejected before fetch");
    }
    {
        vibezoo::settings::WebSettings web;
        web.engines = {{"bad", "json_api", "GET", "https://bad.example", {}, {}, {}, {}, {}, {}, {}, {}, {}, {}},
                       {"good", "json_api", "GET", "https://good.example", {}, {}, {}, {}, {}, {}, {}, {}, {}, {}}};
        web.search_order = {"bad", "good"};
        web.fallback_on_empty = true;
        const auto result = vibezoo::tools::run_search_plan(
            web, "auto", "query", 5,
            [](const vibezoo::settings::WebEngine& engine, std::string& error) {
                if (engine.name == "bad") {
                    error = "boom";
                    return std::vector<vibezoo::tools::SearchHit>{};
                }
                return std::vector<vibezoo::tools::SearchHit>{{"Winner", "https://good.example", "ok"}};
            });
        VZ_CHECK_MSG(result.engine == "good" && result.hits.size() == 1 &&
                         result.hits[0].title == "Winner",
                     "search_order falls through failed engine and names the winner");
        VZ_CHECK_MSG(vibezoo::tools::format_search_results("query", result).find(
                         "- Engine: good") != std::string::npos,
                     "formatted search output names the winning engine");
        const auto failed = vibezoo::tools::run_search_plan(
            web, "auto", "query", 5,
            [](const vibezoo::settings::WebEngine& engine, std::string& error) {
                error = engine.name + " failed";
                return std::vector<vibezoo::tools::SearchHit>{};
            });
        VZ_CHECK_MSG(failed.all_failed && failed.errors.size() == 2,
                     "all-engine failures are retained for the final error");
        const auto unknown = vibezoo::tools::run_search_plan(
            web, "missing", "query", 5,
            [](const vibezoo::settings::WebEngine&, std::string&) {
                return std::vector<vibezoo::tools::SearchHit>{};
            });
        VZ_CHECK_MSG(unknown.unknown_engine, "unknown configured engine name is rejected");
    }

    // FUP-017: VIBEZOO_WEB_PROXY "0"/"false"/"" must not count as proxy opt-in.
    // web_proxy_opted_in() is proxy_transport_active() with use_proxy=false.
    {
        const auto saved_proxy = vztest::get_env(L"VIBEZOO_WEB_PROXY");
        vibezoo::web::HttpClientOptions opts;  // use_proxy = false, like the tool helper
        auto opted_in = [&](const wchar_t* value) {
            vztest::set_env(L"VIBEZOO_WEB_PROXY", std::wstring(value));
            return vibezoo::web::proxy_transport_active(opts);
        };
        VZ_CHECK_MSG(!opted_in(L"0"), "FUP-017 VIBEZOO_WEB_PROXY=0 is not proxy opt-in");
        VZ_CHECK_MSG(!opted_in(L"false"), "FUP-017 VIBEZOO_WEB_PROXY=false is not proxy opt-in");
        VZ_CHECK_MSG(!opted_in(L""), "FUP-017 empty VIBEZOO_WEB_PROXY is not proxy opt-in");
        VZ_CHECK_MSG(opted_in(L"http://127.0.0.1:8080"),
                     "FUP-017 a valid http:// proxy opts into the proxy transport");
        vztest::set_env(L"VIBEZOO_WEB_PROXY", saved_proxy);
    }

    // FUP-027: hostile nested HTML (50k <div> + unmatched </span>) must finish
    // in bounded time, and settings.web.accept_language must hot-reload on the
    // next settings::instance() read instead of being pinned on first use.
    {
        std::string hostile;
        hostile.reserve(50000u * 5u + 50000u * 7u + 32u);
        for (int i = 0; i < 50000; ++i) hostile += "<div>";
        for (int i = 0; i < 50000; ++i) hostile += "</span>";
        hostile += "<p>tail</p>";
        vztest::Stopwatch sw;
        const auto hits = vibezoo::tools::parse_ddg_html(hostile, 10);
        const long long ms = sw.elapsed_ms();
        VZ_CHECK_MSG(ms < 2000,
                     "FUP-027 50k nested <div> + unmatched </span> parse in bounded time (" +
                         std::to_string(ms) + " ms, hits=" + std::to_string(hits.size()) + ")");

        const auto config_path = vibezoo::platform::vibezoo_home() / "config.json";
        std::error_code cfg_ec;
        const bool had_config = std::filesystem::exists(config_path, cfg_ec);
        const std::string saved_config =
            had_config ? vztest::read_text(config_path) : std::string();
        auto write_language = [&](const char* lang) {
            vztest::write_text(config_path,
                               std::string("{\"web\":{\"accept_language\":\"") + lang + "\"}}");
        };
        write_language("ko-KR,ko;q=0.9");
        // settings::instance() re-checks config.json at most once per second.
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        const std::string first_lang = vibezoo::settings::instance().web.accept_language;
        write_language("ja-JP,ja;q=0.8");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        const std::string second_lang = vibezoo::settings::instance().web.accept_language;
        VZ_CHECK_MSG(first_lang == "ko-KR,ko;q=0.9",
                     "FUP-027 accept_language loads from config.json: " + first_lang);
        VZ_CHECK_MSG(second_lang == "ja-JP,ja;q=0.8",
                     "FUP-027 accept_language reload is reflected on the next call: " + second_lang);
        if (had_config) {
            vztest::write_text(config_path, saved_config);
        } else {
            std::filesystem::remove(config_path, cfg_ec);
        }
    }

    // FUP-025: a slow-drip response body must hit the caller's timeout budget
    // (options.timeout_ms * 2 wall clock), not a 30-second floor.
#ifdef _WIN32
    {
        WSADATA wsa{};
        const int wsa_ok = ::WSAStartup(MAKEWORD(2, 2), &wsa);
        VZ_CHECK_MSG(wsa_ok == 0, "FUP-025 WSAStartup ok");
        SOCKET listener = INVALID_SOCKET;
        int port = 0;
        if (wsa_ok == 0) {
            listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port = 0;
            if (listener != INVALID_SOCKET &&
                ::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                ::listen(listener, 1) == 0) {
                int size = sizeof(address);
                ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
                port = ntohs(address.sin_port);
            }
        }
        VZ_CHECK_MSG(port > 0, "FUP-025 slow-drip loopback listener is ready");
        if (port > 0) {
            std::atomic<bool> stop{false};
            std::thread server([&] {
                fd_set set;
                FD_ZERO(&set);
                FD_SET(listener, &set);
                timeval tv{3, 0};
                if (::select(0, &set, nullptr, nullptr, &tv) <= 0) return;
                const SOCKET client = ::accept(listener, nullptr, nullptr);
                if (client == INVALID_SOCKET) return;
                char request[2048];
                (void)::recv(client, request, sizeof(request), 0);
                const std::string head =
                    "HTTP/1.1 200 OK\r\nContent-Length: 100000\r\nConnection: close\r\n\r\n";
                (void)::send(client, head.data(), static_cast<int>(head.size()), 0);
                const char drip = '.';
                for (int i = 0; i < 100 && !stop.load(); ++i) {
                    if (::send(client, &drip, 1, 0) <= 0) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                ::closesocket(client);
            });
            vibezoo::web::HttpClientOptions options;
            options.allow_local_network = true;
            options.use_proxy = false;
            options.timeout_ms = 600;
            const auto start = std::chrono::steady_clock::now();
            const vibezoo::web::HttpResponse response =
                vibezoo::web::http_get("http://127.0.0.1:" + std::to_string(port) + "/drip",
                                       options);
            const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
            stop.store(true);
            server.join();
            VZ_CHECK_MSG(!response.ok && response.error_code == "timeout",
                         "FUP-025 slow-drip body ends in a timeout (code=" + response.error_code +
                             " error=" + response.error + ")");
            VZ_CHECK_MSG(ms < 2500,
                         "FUP-025 slow-drip honors options.timeout_ms (finished in " +
                             std::to_string(ms) + " ms)");
        }
        if (listener != INVALID_SOCKET) ::closesocket(listener);
        if (wsa_ok == 0) ::WSACleanup();
    }
#else
    // Windows-only: WinSock loopback slow-drip server fixture.
#endif
}

// ---------------------------------------------------------------------------
// installer: cheap pure-helper checks (live rename-aside is tier3)
// ---------------------------------------------------------------------------
void suite_installer(const std::filesystem::path& root) {
    const std::vector<std::string> names = vibezoo::install::canonical_tool_names();
    const char* const expected[6] = {"vz_code_graph", "vz_refactor",       "vz_audit",
                                     "vz_whiteboard", "vz_inspect_file",   "vz_web"};
    VZ_CHECK_MSG(names.size() == 6, "6 canonical tool names");
    for (std::size_t i = 0; i < names.size() && i < 6; ++i) {
        VZ_CHECK_MSG(names[i] == expected[i], "canonical name " + std::to_string(i));
    }
    VZ_CHECK(vibezoo::install::is_retired_tool_name("recall_project"));
    VZ_CHECK(!vibezoo::install::is_retired_tool_name("vz_audit"));
    VZ_CHECK(vibezoo::install::legacy_mcp_keys().size() >= 5);

    const auto slugs = vibezoo::install::vibezoo_mode_slugs();
    VZ_CHECK_MSG(slugs.size() == 6, "6 mode slugs (got " + std::to_string(slugs.size()) + ")");
    for (const char* slug :
         {"orchestrator-crow", "project-research", "architect", "code", "debug", "ask"}) {
        VZ_CHECK_MSG(vibezoo::install::is_vibezoo_mode_slug(slug),
                     std::string("slug installed: ") + slug);
    }

    const std::string ko = u8("한글/경로.txt");
    VZ_CHECK(vibezoo::install::path_to_utf8(vibezoo::install::path_from_utf8(ko)) == ko);
    const std::filesystem::path same = root / "installer" / "same.txt";
    VZ_CHECK(vibezoo::install::same_path(same, same));
    VZ_CHECK(vibezoo::install::format_compact_timestamp(1700000000000).size() == 15);

    std::error_code ec;
    std::filesystem::create_directories(root / "installer", ec);
    const auto missing = vibezoo::install::read_json_document(root / "installer" / "nope.json");
    VZ_CHECK(!missing.exists);

    nlohmann::ordered_json doc = nlohmann::ordered_json::object();
    doc["a"] = 1;
    std::string error;
    const auto target = root / "installer" / "roundtrip.json";
    VZ_CHECK(vibezoo::install::write_json_document(target, doc, error));
    const auto back = vibezoo::install::read_json_document(target);
    VZ_CHECK(back.exists && back.parse_ok && back.doc.value("a", 0) == 1);

    auto count_slug = [](const std::string& text, const std::string& slug) {
        std::size_t count = 0;
        const std::string needle = "slug: " + slug;
        for (std::size_t p = text.find(needle); p != std::string::npos;
             p = text.find(needle, p + 1)) {
            ++count;
        }
        return count;
    };

    // Reviewer repro: an item whose FIRST key is a block scalar on the dash line
    // (`- roleDefinition: |`) with `slug: code` on a later line. The old code
    // took the dash column as the scalar parent indent, skipped the slug,
    // treated the item as foreign, and appended a SECOND `slug: code` template
    // block (Zoo Code drops ALL custom modes on a duplicate slug).
    {
        const std::string seeded =
            "customModes:\n"
            "  - roleDefinition: |\n"
            "      You are the user's own coder.\n"
            "    slug: code\n"
            "    name: Code (mine)\n";
        const auto info = vibezoo::install::inspect_custom_modes(seeded);
        VZ_CHECK_MSG(info.slugs.size() == 1 && info.slugs[0] == "code",
                     "inspect_custom_modes extracts slug after dash-line block scalar (got " +
                         std::to_string(info.slugs.size()) + ")");
        const std::string merged = vibezoo::install::render_merged_custom_modes(seeded);
        VZ_CHECK_MSG(count_slug(merged, "code") == 1,
                     "no duplicate `slug: code` after merge (got " +
                         std::to_string(count_slug(merged, "code")) + "): " + merged.substr(0, 400));
        std::size_t total = 0;
        for (const std::string& slug : vibezoo::install::vibezoo_mode_slugs()) {
            VZ_CHECK_MSG(count_slug(merged, slug) == 1,
                         "exactly one `slug: " + slug + "` after merge");
            total += count_slug(merged, slug);
        }
        VZ_CHECK_MSG(total == 6, "6 VibeZoo slugs after merge (got " + std::to_string(total) + ")");
    }

    // Indentation indicators before chomping (`|2-`, `|2+`, `>2-`) are block
    // scalar openers too; a `slug:` line inside the body must not be picked up.
    {
        const std::string seeded =
            "customModes:\n"
            "  - roleDefinition: |2-\n"
            "      body line\n"
            "      slug: not-this-one\n"
            "    slug: my-mode\n"
            "    name: My Mode\n";
        const auto info = vibezoo::install::inspect_custom_modes(seeded);
        VZ_CHECK_MSG(info.slugs.size() == 1 && info.slugs[0] == "my-mode",
                     "|2- block scalar body skipped, sibling slug found (got " +
                         (info.slugs.empty() ? std::string("none") : info.slugs[0]) + ")");
    }

    // A foreign top-level key after customModes: is document footer, not part
    // of the last item's core (it used to be deleted when that item was a
    // replaced VibeZoo slug).
    {
        const std::string seeded =
            "customModes:\n"
            "  - slug: code\n"
            "    name: Code (mine)\n"
            "    roleDefinition: mine\n"
            "someKey: value\n"
            "otherKey:\n"
            "  nested: 1\n";
        const std::string merged = vibezoo::install::render_merged_custom_modes(seeded);
        VZ_CHECK_MSG(merged.find("someKey: value") != std::string::npos,
                     "top-level key after customModes preserved: " + merged);
        VZ_CHECK_MSG(merged.find("otherKey:") != std::string::npos && merged.find("nested: 1") != std::string::npos,
                     "nested footer preserved: " + merged);
        VZ_CHECK_MSG(count_slug(merged, "code") == 1, "code slug replaced in place, once");
    }

    // ---- user PATH entry helpers (pure string logic; no registry IO) ----
    {
        const std::string canonical = "%USERPROFILE%\\.vibezoo\\bin";
        const auto profile = vibezoo::platform::getenv_utf8("USERPROFILE");
        const std::string literal =
            (profile ? *profile : std::string("C:\\Users\\Test")) + "\\.vibezoo\\bin";
        std::string upper_literal = literal;
        for (char& c : upper_literal) {
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        }
        const std::string a = "C:\\Tools\\a";
        const std::string b = "C:\\Tools\\b";

        // contains
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(literal, canonical),
                     "contains: expanded literal matches %USERPROFILE% entry");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(canonical, literal),
                     "contains: unexpanded entry matches literal form");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(canonical, canonical),
                     "contains: unexpanded matches itself");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(a + ";" + literal + ";" + b, canonical),
                     "contains: middle entry found");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(a + ";" + canonical + ";" + b, canonical),
                     "contains: middle unexpanded entry found");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(literal + "\\", canonical),
                     "contains: trailing backslash tolerated");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(a + ";" + literal + "\\;" + b, canonical),
                     "contains: trailing backslash inside PATH tolerated");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry(upper_literal, canonical),
                     "contains: case-insensitive literal");
        VZ_CHECK_MSG(vibezoo::install::path_contains_entry("%userprofile%\\.vibezoo\\bin", canonical),
                     "contains: case-insensitive %var%");
        VZ_CHECK_MSG(!vibezoo::install::path_contains_entry(a + ";" + b, canonical),
                     "contains: absent entry");
        VZ_CHECK_MSG(!vibezoo::install::path_contains_entry("", canonical),
                     "contains: empty PATH");
        VZ_CHECK_MSG(!vibezoo::install::path_contains_entry("C:\\Users\\X\\.vibezoo\\bin2", canonical),
                     "contains: does not match partial segment");

        // add
        const auto added_empty = vibezoo::install::path_add_entry("", canonical);
        VZ_CHECK_MSG(added_empty && *added_empty == canonical,
                     "add: empty current returns entry only");
        const auto added_plain = vibezoo::install::path_add_entry(a, canonical);
        VZ_CHECK_MSG(added_plain && *added_plain == a + ";" + canonical,
                     "add: appends with single separator");
        const auto added_trailing = vibezoo::install::path_add_entry(a + ";", canonical);
        VZ_CHECK_MSG(added_trailing && *added_trailing == a + ";" + canonical,
                     "add: trailing ';' normalized (no double ';')");
        const auto added_double = vibezoo::install::path_add_entry(a + ";;" + b, canonical);
        VZ_CHECK_MSG(added_double && *added_double == a + ";" + b + ";" + canonical,
                     "add: collapses pre-existing empty segments");
        VZ_CHECK_MSG(!vibezoo::install::path_add_entry(a + ";" + canonical, canonical),
                     "add: idempotent when canonical present");
        VZ_CHECK_MSG(!vibezoo::install::path_add_entry(a + ";" + literal + "\\", canonical),
                     "add: idempotent across literal/trailing-backslash forms");
        VZ_CHECK_MSG(!vibezoo::install::path_add_entry(a + ";" + upper_literal, canonical),
                     "add: idempotent case-insensitively");
        if (added_plain) {
            VZ_CHECK_MSG(added_plain->find(";;") == std::string::npos &&
                             added_plain->front() != ';' && added_plain->back() != ';',
                         "add: separator hygiene");
        }

        // remove
        VZ_CHECK_MSG(!vibezoo::install::path_remove_entry(a + ";" + b, canonical),
                     "remove: absent returns nullopt");
        VZ_CHECK_MSG(!vibezoo::install::path_remove_entry("", canonical),
                     "remove: empty PATH returns nullopt");
        const auto removed_first =
            vibezoo::install::path_remove_entry(canonical + ";" + a + ";" + b, canonical);
        VZ_CHECK_MSG(removed_first && *removed_first == a + ";" + b, "remove: first entry");
        const auto removed_middle =
            vibezoo::install::path_remove_entry(a + ";" + canonical + ";" + b, canonical);
        VZ_CHECK_MSG(removed_middle && *removed_middle == a + ";" + b, "remove: middle entry");
        const auto removed_last =
            vibezoo::install::path_remove_entry(a + ";" + b + ";" + canonical, canonical);
        VZ_CHECK_MSG(removed_last && *removed_last == a + ";" + b, "remove: last entry");
        const auto removed_only = vibezoo::install::path_remove_entry(canonical, canonical);
        VZ_CHECK_MSG(removed_only && removed_only->empty(),
                     "remove: sole entry yields empty string");
        const auto removed_literal =
            vibezoo::install::path_remove_entry(a + ";" + literal + ";" + b, canonical);
        VZ_CHECK_MSG(removed_literal && *removed_literal == a + ";" + b,
                     "remove: literal form removed by %USERPROFILE% entry");
        const auto removed_cleanup =
            vibezoo::install::path_remove_entry(a + ";;" + canonical + ";;" + b, canonical);
        VZ_CHECK_MSG(removed_cleanup && *removed_cleanup == a + ";" + b,
                     "remove: cleans leading/double separators");
        const auto removed_edges =
            vibezoo::install::path_remove_entry(";" + canonical + ";", canonical);
        VZ_CHECK_MSG(removed_edges && removed_edges->empty(),
                     "remove: cleans surrounding separators");
        if (removed_middle) {
            VZ_CHECK_MSG(
                removed_middle->find(";;") == std::string::npos &&
                    removed_middle->front() != ';' && removed_middle->back() != ';' &&
                    !vibezoo::install::path_remove_entry(*removed_middle, canonical).has_value(),
                "remove: separator hygiene and second remove is nullopt");
        }
        // round-trip: add then remove restores the original value byte-for-byte
        const std::string base = a + ";" + b;
        const auto round_added = vibezoo::install::path_add_entry(base, canonical);
        VZ_CHECK_MSG(round_added.has_value(), "roundtrip: add present");
        if (round_added) {
            const auto round_removed = vibezoo::install::path_remove_entry(*round_added, canonical);
            VZ_CHECK_MSG(round_removed && *round_removed == base,
                         "roundtrip: remove restores original PATH byte-for-byte");
        }
    }

    // ---- N12: FIX-001 default alwaysAllow, FIX-065 modes YAML hardening ----
    {
        const std::filesystem::path inst = root / "n12_installer";
        std::error_code n12_ec;
        std::filesystem::create_directories(inst, n12_ec);
        const std::filesystem::path exe = vztest::exe_path();
        const std::filesystem::path settings = inst / "zoo" / "mcp_settings.json";
        const std::filesystem::path bin_dir = inst / "bin";

        // Fresh install: alwaysAllow == ["vz_code_graph"], VIBEZOO_LANG=ko recorded.
        vztest::set_env(L"VIBEZOO_LANG", std::wstring(L"ko"));
        const vztest::RunResult fresh = vztest::run_exe(
            exe,
            {L"install", L"--tools", L"zoo-code", L"--bin-dir", bin_dir.wstring(),
             L"--zoo-settings", settings.wstring(), L"--json"},
            inst, 120000);
        vztest::set_env(L"VIBEZOO_LANG", std::nullopt);
        VZ_CHECK_MSG(fresh.exit_code == 0, "N12 fresh install exit 0: " + fresh.err);
        {
            const auto fresh_doc = vibezoo::install::read_json_document(settings);
            VZ_CHECK_MSG(fresh_doc.parse_ok && fresh_doc.is_object, "N12 fresh mcp_settings parses");
            const auto& entry = fresh_doc.doc["mcpServers"]["vibezoo"];
            VZ_CHECK_MSG(entry.contains("alwaysAllow") && entry["alwaysAllow"].is_array() &&
                             entry["alwaysAllow"].size() == 1 &&
                             entry["alwaysAllow"][0].get<std::string>() == "vz_code_graph",
                         "N12 fresh install alwaysAllow == [\"vz_code_graph\"]: " +
                             entry["alwaysAllow"].dump());
            VZ_CHECK_MSG(entry["env"]["VIBEZOO_LANG"] == "ko",
                         "N12 VIBEZOO_LANG=ko recorded in fresh install env");
        }

        // Merge preserves non-retired user additions, purges retired names.
        {
            nlohmann::ordered_json seed = nlohmann::ordered_json::object();
            seed["mcpServers"]["vibezoo"]["alwaysAllow"] = nlohmann::ordered_json::array(
                {"vz_refactor", "recall_project", "my_custom_tool"});
            seed["customKey"] = "keep-me";
            std::string werr;
            VZ_CHECK(vibezoo::install::write_json_document(settings, seed, werr));
            const vztest::RunResult merge = vztest::run_exe(
                exe,
                {L"install", L"--tools", L"zoo-code", L"--bin-dir", bin_dir.wstring(),
                 L"--zoo-settings", settings.wstring(), L"--json"},
                inst, 120000);
            VZ_CHECK_MSG(merge.exit_code == 0, "N12 merge install exit 0");
            const auto merge_doc = vibezoo::install::read_json_document(settings);
            const std::string dumped = merge_doc.doc["mcpServers"]["vibezoo"]["alwaysAllow"].dump();
            VZ_CHECK_MSG(dumped.find("vz_code_graph") != std::string::npos &&
                             dumped.find("vz_refactor") != std::string::npos &&
                             dumped.find("my_custom_tool") != std::string::npos,
                         "N12 user alwaysAllow additions preserved: " + dumped);
            VZ_CHECK_MSG(dumped.find("recall_project") == std::string::npos,
                         "N12 retired alwaysAllow names purged: " + dumped);
            VZ_CHECK_MSG(merge_doc.doc.value("customKey", "") == "keep-me",
                         "N12 foreign top-level key preserved");
        }

        // FUP-008: an existing alwaysAllow holding exactly the pre-Wave1
        // default of all 6 tools is a legacy default, not a user choice: the
        // merge downgrades it to ["vz_code_graph"]. A user subset is preserved.
        {
            nlohmann::ordered_json seed = nlohmann::ordered_json::object();
            seed["mcpServers"]["vibezoo"]["alwaysAllow"] = nlohmann::ordered_json::array(
                {"vz_web", "vz_audit", "vz_code_graph", "vz_inspect_file", "vz_whiteboard",
                 "vz_refactor"});
            std::string werr;
            VZ_CHECK(vibezoo::install::write_json_document(settings, seed, werr));
            const vztest::RunResult downgrade = vztest::run_exe(
                exe,
                {L"install", L"--tools", L"zoo-code", L"--bin-dir", bin_dir.wstring(),
                 L"--zoo-settings", settings.wstring(), L"--json"},
                inst, 120000);
            const auto fup008_doc = vibezoo::install::read_json_document(settings);
            const auto& allow = fup008_doc.doc["mcpServers"]["vibezoo"]["alwaysAllow"];
            VZ_CHECK_MSG(downgrade.exit_code == 0 && allow.is_array() && allow.size() == 1 &&
                             allow[0].get<std::string>() == "vz_code_graph",
                         "FUP-008 pre-Wave1 6-tool alwaysAllow downgrades to "
                         "[\"vz_code_graph\"]: " +
                             allow.dump());
        }
        {
            nlohmann::ordered_json seed = nlohmann::ordered_json::object();
            seed["mcpServers"]["vibezoo"]["alwaysAllow"] =
                nlohmann::ordered_json::array({"vz_code_graph", "vz_audit"});
            std::string werr;
            VZ_CHECK(vibezoo::install::write_json_document(settings, seed, werr));
            const vztest::RunResult keep = vztest::run_exe(
                exe,
                {L"install", L"--tools", L"zoo-code", L"--bin-dir", bin_dir.wstring(),
                 L"--zoo-settings", settings.wstring(), L"--json"},
                inst, 120000);
            const auto fup008_keep_doc = vibezoo::install::read_json_document(settings);
            const auto& allow = fup008_keep_doc.doc["mcpServers"]["vibezoo"]["alwaysAllow"];
            std::set<std::string> fup008_names;
            for (const auto& item : allow) {
                if (item.is_string()) fup008_names.insert(item.get<std::string>());
            }
            VZ_CHECK_MSG(keep.exit_code == 0 && fup008_names.size() == 2 &&
                             fup008_names.count("vz_code_graph") == 1 &&
                             fup008_names.count("vz_audit") == 1,
                         "FUP-008 user subset [\"vz_code_graph\",\"vz_audit\"] preserved: " +
                             allow.dump());
        }

        // Binary failure (target path blocked by a directory): zero settings
        // or config.json writes, exit 1.
        {
            const std::filesystem::path blocker_file = inst / "blocker_file";
            vztest::write_text(blocker_file, "a file cannot be a parent directory");
            const std::filesystem::path fail_bin = blocker_file / "bin";
            const std::filesystem::path fail_settings = inst / "binfail" / "mcp_settings.json";
            vztest::write_text(fail_settings, R"({"mcpServers":{"foreign":{"command":"x"}}})");
            const std::string before = vztest::read_text(fail_settings);
            const std::filesystem::path cfg_path = vibezoo::platform::vibezoo_home() / "config.json";
            std::error_code cfg_ec;
            std::filesystem::remove(cfg_path, cfg_ec);
            const vztest::RunResult failed = vztest::run_exe(
                exe,
                {L"install", L"--tools", L"zoo-code", L"--bin-dir", fail_bin.wstring(),
                 L"--zoo-settings", fail_settings.wstring(), L"--json"},
                inst, 60000);
            VZ_CHECK_MSG(failed.exit_code == 1,
                         "N12 blocked binary install exits 1 (got " +
                             std::to_string(failed.exit_code) + ")");
            VZ_CHECK_MSG(vztest::read_text(fail_settings) == before,
                         "N12 blocked binary leaves mcp_settings byte-identical");
            VZ_CHECK_MSG(!std::filesystem::exists(fail_settings.parent_path() / "custom_modes.yaml"),
                         "N12 blocked binary writes no custom_modes.yaml");
            VZ_CHECK_MSG(!std::filesystem::exists(cfg_path),
                         "N12 blocked binary writes no config.json");
            const auto report = nlohmann::ordered_json::parse(failed.out, nullptr, false);
            VZ_CHECK_MSG(!report.is_discarded() && report.value("status", "") == "failed",
                         "N12 blocked binary report status failed");
        }

        // Uninstall symmetry: --tools cursor removes only cursor; --tools all
        // cleans every IDE target install registers.
        {
            const std::filesystem::path home = vibezoo::platform::home_dir();
            const std::vector<std::pair<std::filesystem::path, std::string>> targets = {
                {home / ".cursor" / "mcp.json", "vibezoo"},
                {home / ".cline" / "mcp_settings.json", "vibezoo"},
                {home / ".gemini" / "config" / "plugins" / "vibezoo" / "mcp_config.json",
                 "vibezoo"},
                {home / ".claude" / "plugins" / "vibezoo" / ".mcp.json", "vibezoo"},
            };
            for (const auto& [path, ignored] : targets) {
                (void)ignored;
                vztest::write_text(
                    path,
                    R"({"mcpServers":{"vibezoo":{"command":"vibezoo"},"foreign":{"command":"keep"}}})");
            }
            const vztest::RunResult cur = vztest::run_exe(
                exe, {L"uninstall", L"--tools", L"cursor", L"--json"}, inst, 30000);
            VZ_CHECK_MSG(cur.exit_code == 0, "N12 uninstall --tools cursor exit 0: " + cur.err);
            const auto cursor_doc =
                vibezoo::install::read_json_document(home / ".cursor" / "mcp.json");
            VZ_CHECK_MSG(cursor_doc.parse_ok &&
                             !cursor_doc.doc["mcpServers"].contains("vibezoo") &&
                             cursor_doc.doc["mcpServers"].contains("foreign"),
                         "N12 uninstall cursor removes vibezoo, keeps foreign");
            const auto cline_doc =
                vibezoo::install::read_json_document(home / ".cline" / "mcp_settings.json");
            VZ_CHECK_MSG(cline_doc.parse_ok && cline_doc.doc["mcpServers"].contains("vibezoo"),
                         "N12 uninstall cursor leaves cline untouched");

            const vztest::RunResult all =
                vztest::run_exe(exe, {L"uninstall", L"--tools", L"all", L"--json"}, inst, 30000);
            VZ_CHECK_MSG(all.exit_code == 0, "N12 uninstall --tools all exit 0: " + all.err);
            for (const auto& [path, ignored] : targets) {
                (void)ignored;
                const auto all_doc = vibezoo::install::read_json_document(path);
                VZ_CHECK_MSG(all_doc.parse_ok &&
                                 !all_doc.doc["mcpServers"].contains("vibezoo") &&
                                 all_doc.doc["mcpServers"].contains("foreign"),
                             "N12 uninstall all cleans " + vibezoo::install::path_to_utf8(path));
            }
            const vztest::RunResult bad =
                vztest::run_exe(exe, {L"uninstall", L"--tools", L"bogus"}, inst, 30000);
            VZ_CHECK_MSG(bad.exit_code == 2, "N12 uninstall unknown --tools exits 2");
        }

        // FIX-065 modes_yaml: quoted prompt containing "slug: code" and "- item"
        // survives merge; flow sequence rejected (file untouched); empty render
        // is customModes: []; file without customModes key rejected.
        {
            const std::filesystem::path modes = inst / "modes" / "custom_modes.yaml";
            std::filesystem::create_directories(modes.parent_path(), n12_ec);
            const std::string seeded =
                "customModes:\n"
                "  - slug: user-quoted\n"
                "    name: User Quoted\n"
                "    roleDefinition: \"You are helpful.\n"
                "      Never write slug: code or\n"
                "      - item here.\"\n"
                "    whenToUse: 'single quoted\n"
                "    slug: code\n"
                "    - item\n"
                "    end'\n"
                "    description: plain\n";
            vztest::write_text(modes, seeded);
            const auto info = vibezoo::install::inspect_custom_modes(seeded);
            VZ_CHECK_MSG(info.slugs.size() == 1 && info.slugs[0] == "user-quoted",
                         "N12 quote-aware slug extraction (got " +
                             (info.slugs.empty() ? std::string("none") : info.slugs[0]) + ")");
            const std::string merged = vibezoo::install::render_merged_custom_modes(seeded);
            VZ_CHECK_MSG(merged.find("slug: user-quoted") != std::string::npos &&
                             merged.find("Never write slug: code or") != std::string::npos &&
                             merged.find("- item here.") != std::string::npos,
                         "N12 quoted prompt content preserved verbatim");
            const auto merged_info = vibezoo::install::inspect_custom_modes(merged);
            VZ_CHECK_MSG(merged_info.slugs.size() == 7,
                         "N12 merged modes = 1 user + 6 VibeZoo (got " +
                             std::to_string(merged_info.slugs.size()) + ")");
            for (const std::string& slug : vibezoo::install::vibezoo_mode_slugs()) {
                VZ_CHECK_MSG(merged.find("slug: " + slug) != std::string::npos,
                             "N12 merged modes contain " + slug);
            }
            // Flow sequence: rejected, never deleted.
            const std::filesystem::path flow = inst / "modes" / "flow_modes.yaml";
            const std::string flow_text = "customModes: [{slug: user, name: U}]\n";
            vztest::write_text(flow, flow_text);
            const auto flow_result = vibezoo::install::merge_custom_modes(flow, false);
            VZ_CHECK_MSG(flow_result.status == "error",
                         "N12 flow sequence merge rejected: " + flow_result.status);
            VZ_CHECK_MSG(vztest::read_text(flow) == flow_text,
                         "N12 flow sequence file left untouched");
            // Missing customModes key in a non-empty file: rejected.
            const std::filesystem::path nokey = inst / "modes" / "no_key.yaml";
            const std::string nokey_text = "someOtherKey: value\n";
            vztest::write_text(nokey, nokey_text);
            const auto nokey_result = vibezoo::install::merge_custom_modes(nokey, false);
            VZ_CHECK_MSG(nokey_result.status == "error",
                         "N12 non-empty file without customModes key rejected");
            VZ_CHECK_MSG(vztest::read_text(nokey) == nokey_text,
                         "N12 key-less file not appended to");
            // Removing every VibeZoo mode renders customModes: [].
            const std::filesystem::path empty_after = inst / "modes" / "only_vz.yaml";
            vztest::write_text(empty_after,
                               "customModes:\n  - slug: code\n    name: VibeZoo Code\n");
            const auto removed = vibezoo::install::remove_vibezoo_modes(empty_after);
            VZ_CHECK_MSG(removed.status == "cleaned" && removed.item_count == 1,
                         "N12 remove_vibezoo_modes cleans one slug");
            const std::string after_remove = vztest::read_text(empty_after);
            VZ_CHECK_MSG(after_remove.find("customModes: []") != std::string::npos &&
                             after_remove.find("customModes:\n") == std::string::npos,
                         "N12 empty customModes renders as customModes: []: " + after_remove);
        }

        // FIX-064 resolve_install_target: never ProgramData/C:\vibezoo, fail-closed.
        {
            const auto ok_target =
                vibezoo::install::resolve_install_target(bin_dir, true);
            const std::string ok_text = vibezoo::install::path_to_utf8(ok_target);
            VZ_CHECK_MSG(!ok_target.empty() &&
                             ok_text.find("ProgramData") == std::string::npos &&
                             ok_text.find("c:\\vibezoo") == std::string::npos,
                         "N12 resolve_install_target returns user dir: " + ok_text);
            const std::filesystem::path blocker = inst / "not_a_dir";
            vztest::write_text(blocker, "file blocks directory creation");
            std::string err;
            const auto bad_target =
                vibezoo::install::resolve_install_target(blocker / "bin", true, &err);
            VZ_CHECK_MSG(bad_target.empty(), "N12 unresolvable target fails closed");
            VZ_CHECK_MSG(err.find("VIBEZOO_HOME") != std::string::npos,
                         "N12 failure guidance mentions VIBEZOO_HOME: " + err);
        }

        // FIX-066 Insiders settings discovery: only an existing Insiders
        // globalStorage dir should win over the missing stable dir.
#ifdef _WIN32
        {
            const std::filesystem::path appdata = inst / "appdata_insiders";
            const std::filesystem::path insiders_dir =
                appdata / "Code - Insiders" / "User" / "globalStorage" /
                "zoocodeorganization.zoo-code" / "settings";
            std::filesystem::create_directories(insiders_dir, n12_ec);
            const auto saved_appdata = vibezoo::platform::getenv_utf8("APPDATA");
            const std::string appdata_narrow = vibezoo::install::path_to_utf8(appdata);
            SetEnvironmentVariableW(L"APPDATA", appdata.wstring().c_str());
            _putenv_s("APPDATA", appdata_narrow.c_str());
            const auto resolved = vibezoo::install::resolve_settings_file({});
            if (saved_appdata) {
                SetEnvironmentVariableW(L"APPDATA",
                                        vibezoo::platform::utf8_to_utf16(*saved_appdata).c_str());
                _putenv_s("APPDATA", saved_appdata->c_str());
            } else {
                SetEnvironmentVariableW(L"APPDATA", nullptr);
                _putenv_s("APPDATA", "");
            }
            VZ_CHECK_MSG(vibezoo::install::same_path(resolved.parent_path(), insiders_dir),
                         "N12 resolve_settings_file prefers existing Insiders dir: " +
                             vibezoo::install::path_to_utf8(resolved));
        }
#else
        // Windows-only: APPDATA-based VS Code Insiders discovery is Win32-only.
#endif
    }
}

// ---------------------------------------------------------------------------
// doctor: 8 checks on an empty sandbox, sane exit code, never crashes
// ---------------------------------------------------------------------------
void suite_doctor(const std::filesystem::path& root) {
    const std::filesystem::path ws = root / "doctor_ws";
    std::error_code ec;
    std::filesystem::create_directories(ws, ec);

    vibezoo::cli::DoctorOptions opts;
    opts.json = true;
    opts.workspace = ws;

    nlohmann::ordered_json report;
    try {
        report = vibezoo::cli::build_doctor_report(opts);
        VZ_CHECK(true);
    } catch (const std::exception& e) {
        VZ_CHECK_MSG(false, std::string("build_doctor_report threw: ") + e.what());
        return;
    }
    VZ_CHECK_MSG(report.contains("checks") && report["checks"].size() == 9,
                 "9 checks on empty sandbox");
    static const char* const kAllowed[] = {"pass", "warn", "info", "fail"};
    int fail_count = 0;
    for (const auto& c : report["checks"]) {
        const std::string status = c.value("status", "");
        VZ_CHECK_MSG(std::any_of(std::begin(kAllowed), std::end(kAllowed),
                                 [&](const char* s) { return status == s; }),
                     "known status '" + status + "' for " + c.value("id", "?"));
        if (status == "fail") ++fail_count;
    }
    const std::string overall = report.value("overall", "");
    VZ_CHECK_MSG(overall == "healthy" || overall == "degraded" || overall == "critical",
                 "overall in healthy|degraded|critical: " + overall);
    // Empty sandbox has no installed binary -> binary_integrity fails, so
    // overall must be critical and run_doctor must return 1 (never crash).
    VZ_CHECK_MSG(fail_count >= 1, "empty sandbox reports the missing binary");

    const int rc = vibezoo::cli::run_doctor(opts);
    VZ_CHECK_MSG(rc == 0 || rc == 1, "doctor exit code is 0 or 1");
    VZ_CHECK_MSG(rc == (overall == "critical" ? 1 : 0),
                 "doctor exit code matches overall severity");

    {
        vztest::write_text(vibezoo::platform::vibezoo_home() / "config.json",
                           R"({"web":{"engines":[)"
                           R"({"name":"bad","type":"json_api","url":"file:///x",)"
                           R"("results_path":"items","title_path":"title","link_path":"url",)"
                           R"("snippet_path":"description"},)"
                           R"({"name":"bad","type":"html_scrape","url":"https://example.com"}]}})");
        const auto warned = vibezoo::cli::build_doctor_report(opts);
        VZ_CHECK_MSG(warned["checks"].size() == 9,
                     "doctor keeps 9 checks after adding user config validation");
        bool found = false;
        for (const auto& check : warned["checks"]) {
            if (check.value("id", "") != "workspace_config") continue;
            found = true;
            VZ_CHECK_MSG(check.value("status", "") == "warn",
                         "doctor warns on invalid user config engine");
            const std::string errors = check["detail"]["validation_errors"].dump();
            VZ_CHECK_MSG(errors.find("scheme must be http or https") != std::string::npos &&
                             errors.find("duplicate engine name") != std::string::npos &&
                             errors.find("result_selector") != std::string::npos,
                         "doctor detail names scheme, duplicate, and selector problems");
        }
        VZ_CHECK_MSG(found, "doctor workspace_config check is present");
    }

    // ---- N12: FIX-067 optional_tools + workspace IPC detail ---------------
    {
        bool found_optional = false;
        bool found_ipc = false;
        for (const auto& check : report["checks"]) {
            const std::string id = check.value("id", "");
            if (id == "optional_tools") {
                found_optional = true;
                VZ_CHECK_MSG(check.value("status", "") == "pass" ||
                                 check.value("status", "") == "info",
                             "optional_tools is info/pass, never degraded");
                const auto& d = check["detail"];
                VZ_CHECK_MSG(d.contains("git") && d["git"].is_boolean() &&
                                 d.contains("tesseract") && d["tesseract"].is_boolean() &&
                                 d.contains("pdftotext") && d["pdftotext"].is_boolean() &&
                                 d.contains("exa_api_key_set") &&
                                 d["exa_api_key_set"].is_boolean(),
                             "optional_tools detail has boolean git/tesseract/pdftotext/exa flags");
            }
            if (id == "ipc_and_storage") {
                found_ipc = true;
                VZ_CHECK_MSG(check["detail"].contains("workspace_key") &&
                                 check["detail"].contains("registry_path"),
                             "ipc_and_storage reports workspace_key and registry_path");
                const std::string home_env = vibezoo::platform::path_to_utf8(
                    vibezoo::platform::vibezoo_home());
                VZ_CHECK_MSG(home_env.empty() ||
                                 check["detail"].value("registry_path", "").find(home_env) !=
                                     std::string::npos,
                             "registry_path is VIBEZOO_HOME-aware: " +
                                 check["detail"].value("registry_path", ""));
            }
        }
        VZ_CHECK_MSG(found_optional, "doctor includes optional_tools check");
        VZ_CHECK_MSG(found_ipc, "doctor includes ipc_and_storage check");
    }

    // FUP-037: the doctor help screen lists --zoo-settings <path> in both the
    // EN and KO flag tables (it used to be supported but undocumented).
    {
        vibezoo::i18n::set_override_locale("en");
        const std::string en_help = vibezoo::i18n::help_text("doctor");
        vibezoo::i18n::set_override_locale("ko");
        const std::string ko_help = vibezoo::i18n::help_text("doctor");
        vibezoo::i18n::set_override_locale("");
        VZ_CHECK_MSG(en_help.find("--zoo-settings <path>") != std::string::npos,
                     "FUP-037 doctor --help (en) lists --zoo-settings: " + en_help);
        VZ_CHECK_MSG(ko_help.find("--zoo-settings <path>") != std::string::npos,
                     "FUP-037 doctor --help (ko) lists --zoo-settings: " + ko_help);
    }
}

// ---------------------------------------------------------------------------
// doc_extractor: encoding detection, DOCX self-closing tags, PDF fail-closed
// ---------------------------------------------------------------------------
void suite_doc_extractor(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    const fs::path ws = root / "doc_extractor";
    std::error_code ec;
    fs::create_directories(ws, ec);

    // 1. UTF-8 and UTF-8-SIG
    {
        const std::string utf8 = "hello 한글";
        const auto r = vibezoo::vision::decode_text_bytes(
            reinterpret_cast<const std::uint8_t*>(utf8.data()), utf8.size());
        VZ_CHECK_MSG(r.ok && r.encoding == "utf-8" && r.text == utf8,
                     "decode_text_bytes UTF-8: " + r.encoding);

        const std::string sig = std::string("\xEF\xBB\xBF") + utf8;
        const auto rs = vibezoo::vision::decode_text_bytes(
            reinterpret_cast<const std::uint8_t*>(sig.data()), sig.size());
        VZ_CHECK_MSG(rs.ok && rs.encoding == "utf-8-sig" && rs.text == utf8,
                     "decode_text_bytes UTF-8-SIG: " + rs.encoding);
    }

    // 2. UTF-16LE / UTF-16BE with BOM and BOM-less (FUP-033)
    {
        const std::uint8_t le_bom[] = {0xFF, 0xFE, 'h', 0x00, 'i', 0x00, '!', 0x00, '\n', 0x00};
        const auto r_le_bom = vibezoo::vision::decode_text_bytes(le_bom, sizeof(le_bom));
        VZ_CHECK_MSG(r_le_bom.ok && r_le_bom.encoding == "utf-16le" && r_le_bom.text == "hi!\n",
                     "decode_text_bytes UTF-16LE BOM: " + r_le_bom.encoding);

        const std::uint8_t be_bom[] = {0xFE, 0xFF, 0x00, 'h', 0x00, 'i', 0x00, '!', 0x00, '\n'};
        const auto r_be_bom = vibezoo::vision::decode_text_bytes(be_bom, sizeof(be_bom));
        VZ_CHECK_MSG(r_be_bom.ok && r_be_bom.encoding == "utf-16be" && r_be_bom.text == "hi!\n",
                     "decode_text_bytes UTF-16BE BOM: " + r_be_bom.encoding);

        // BOM-less UTF-16LE: >=4 NULs in odd positions, 0 NULs in even positions.
        const std::uint8_t le_nobom[] = {'h', 0x00, 'e', 0x00, 'l', 0x00, 'l', 0x00, 'o', 0x00};
        const auto r_le_nb = vibezoo::vision::decode_text_bytes(le_nobom, sizeof(le_nobom));
        VZ_CHECK_MSG(r_le_nb.ok && r_le_nb.encoding == "utf-16le" && r_le_nb.text == "hello",
                     "FUP-033 decode_text_bytes BOM-less UTF-16LE: " + r_le_nb.encoding + " -> " +
                         r_le_nb.text);

        // BOM-less UTF-16BE: >=4 NULs in even positions, 0 NULs in odd positions.
        const std::uint8_t be_nobom[] = {0x00, 'h', 0x00, 'e', 0x00, 'l', 0x00, 'l', 0x00, 'o'};
        const auto r_be_nb = vibezoo::vision::decode_text_bytes(be_nobom, sizeof(be_nobom));
        VZ_CHECK_MSG(r_be_nb.ok && r_be_nb.encoding == "utf-16be" && r_be_nb.text == "hello",
                     "FUP-033 decode_text_bytes BOM-less UTF-16BE: " + r_be_nb.encoding + " -> " +
                         r_be_nb.text);
    }

    // 3. CP949 / UHC extended Hangul (FUP-033)
    {
        // "가" = 0xB0 0xA1, "한글" = 0xC7 0xD1 0xB1 0xDB, UHC "뷁" = 0x8F 0xA1, UHC 0x81 0x41 = "갂"
        const std::uint8_t cp949_bytes[] = {0xB0, 0xA1, ' ', 0x8F, 0xA1, ' ', 0x81, 0x41, ' ',
                                            0xC7, 0xD1, 0xB1, 0xDB};
        const auto r_cp = vibezoo::vision::decode_text_bytes(cp949_bytes, sizeof(cp949_bytes));
        VZ_CHECK_MSG(r_cp.ok && r_cp.encoding == "cp949" &&
                         r_cp.text.find(u8("한글")) != std::string::npos &&
                         r_cp.text.find(u8("가")) != std::string::npos,
                     "FUP-033 decode_text_bytes CP949/UHC: " + r_cp.encoding + " -> " + r_cp.text);

        // Extended UHC with lead 0x81..0xA0 and trail 0x41..0x5A only.
        const std::uint8_t uhc_only[] = {0x81, 0x41, 0x81, 0x42, 0x81, 0x43};
        const auto r_uhc = vibezoo::vision::decode_text_bytes(uhc_only, sizeof(uhc_only));
        VZ_CHECK_MSG(r_uhc.ok && r_uhc.encoding == "cp949" && !r_uhc.text.empty(),
                     "FUP-033 decode_text_bytes UHC 0x81..0xA0 extended Hangul: " + r_uhc.encoding);
    }

    // 4. Shift-JIS
    {
        // "日本語テスト" in Shift-JIS
        const std::uint8_t sjis[] = {0x93, 0xFA, 0x96, 0x7B, 0x8C, 0xEA, 0x83, 0x65, 0x83, 0x58,
                                     0x83, 0x67};
        const auto r_sjis = vibezoo::vision::decode_text_bytes(sjis, sizeof(sjis));
        VZ_CHECK_MSG(r_sjis.ok && (r_sjis.encoding == "shift-jis" || r_sjis.encoding == "cp949"),
                     "decode_text_bytes Shift-JIS decoded cleanly: " + r_sjis.encoding);
    }

    // 5. Latin-1 fallback
    {
        const std::uint8_t latin1[] = {'c', 'a', 'f', 0xE9};
        const auto r_lat = vibezoo::vision::decode_text_bytes(latin1, sizeof(latin1));
        VZ_CHECK_MSG(r_lat.ok && !r_lat.text.empty(),
                     "decode_text_bytes Latin-1 fallback succeeds: " + r_lat.encoding);
    }

    // 6. DOCX self-closing <w:tbl/> and <w:tr/> (FUP-033) + mc:Fallback skip
    {
        auto make_docx = [](const fs::path& out_path,
                            const std::vector<std::pair<std::string, std::string>>& entries) -> bool {
            mz_zip_archive zip{};
            if (mz_zip_writer_init_heap(&zip, 0, 0) == MZ_FALSE) return false;
            bool ok = true;
            for (const auto& e : entries) {
                if (mz_zip_writer_add_mem(&zip, e.first.c_str(), e.second.data(),
                                          e.second.size(),
                                          static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION)) ==
                    MZ_FALSE) {
                    ok = false;
                    break;
                }
            }
            void* buf = nullptr;
            size_t len = 0;
            if (ok && mz_zip_writer_finalize_heap_archive(&zip, &buf, &len) == MZ_FALSE) {
                ok = false;
            }
            if (ok && buf) {
                ok = vibezoo::platform::atomic_write_text(
                    out_path, std::string_view(static_cast<const char*>(buf), len));
            }
            if (buf) mz_free(buf);
            mz_zip_writer_end(&zip);
            return ok;
        };

        const std::string doc_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<w:document><w:body>"
            "<w:tbl/>"
            "<w:tr/>"
            "<w:p><w:r><w:t>ok_after_self_close</w:t></w:r></w:p>"
            "<mc:AlternateContent><mc:Choice><w:p><w:r><w:t>choice_text</w:t></w:r></w:p></mc:Choice>"
            "<mc:Fallback><w:p><w:r><w:t>fallback_skip</w:t></w:r></w:p></mc:Fallback></mc:AlternateContent>"
            "<w:tbl><w:tr><w:tc><w:p/></w:tc><w:tc><w:p><w:r><w:t>cell2</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
            "</w:body></w:document>";
        const fs::path docx_path = ws / "self_close.docx";
        VZ_CHECK(make_docx(docx_path, {{"word/document.xml", doc_xml}}));
        const auto dx = vibezoo::vision::extract_docx(docx_path);
        VZ_CHECK_MSG(dx.ok && dx.text.find("ok_after_self_close") != std::string::npos &&
                         dx.text.find("choice_text") != std::string::npos &&
                         dx.text.find("fallback_skip") == std::string::npos &&
                         dx.text.find("cell2") != std::string::npos,
                     "FUP-033 DOCX self-closing <w:tbl/>/<w:tr/> and mc:Fallback: " + dx.text);
    }

    // 7. extract_pdf fail-closed on missing/invalid/corrupt PDF
    {
        const auto miss = vibezoo::vision::extract_pdf(ws / "does_not_exist.pdf");
        VZ_CHECK_MSG(!miss.ok && !miss.error.empty(), "extract_pdf missing file fails closed");
        const fs::path bad_pdf = ws / "corrupt.pdf";
        vztest::write_text(bad_pdf, "not a real pdf payload");
        const auto bad = vibezoo::vision::extract_pdf(bad_pdf);
        VZ_CHECK_MSG(!bad.ok && !bad.error.empty(), "extract_pdf corrupt file fails closed");
    }
}

}  // namespace

int main(int argc, char** argv) {
    vztest::TempDir td("unit_all");
    const std::filesystem::path home = td.sub("home");
    vztest::isolate_user_env(home);
    const std::filesystem::path root = td.path();
    std::error_code cwd_ec;
    std::filesystem::current_path(root, cwd_ec);
    VZ_CHECK_MSG(!cwd_ec, "unit suite cwd is its sandbox root");

    const std::string suite = argc > 1 ? argv[1] : "all";
    struct Entry {
        const char* name;
        void (*fn)(const std::filesystem::path&);
    };
    static const Entry kSuites[] = {
        {"platform", &suite_platform},
        {"error_registry", &suite_error_registry},
        {"ast", &suite_ast},
        {"code_graph", &suite_code_graph},
        {"refactor", &suite_refactor},
        {"audit", &suite_audit},
        {"whiteboard", &suite_whiteboard},
        {"ssa", &suite_ssa},
        {"html_markdown", &suite_html_markdown},
        {"http_ssrf", &suite_http_ssrf},
        {"installer", &suite_installer},
        {"doctor", &suite_doctor},
        {"doc_extractor", &suite_doc_extractor},
    };

    bool ran_any = false;
    for (const Entry& e : kSuites) {
        if (suite != "all" && suite != e.name) continue;
        ran_any = true;
        vztest::Stopwatch sw;
        try {
            e.fn(root);
        } catch (const std::exception& ex) {
            vztest::check(false, std::string("suite ") + e.name + " threw: " + ex.what());
        }
        logf("[unit] %-16s %lld ms\n", e.name, sw.elapsed_ms());
    }
    if (!ran_any) {
        std::fprintf(stderr, "unknown suite '%s'\n", suite.c_str());
        return 2;
    }

    const std::string label = suite == "all" ? std::string("unit_all")
                                             : std::string("unit_") + suite;
    return vztest::report(label.c_str());
}
