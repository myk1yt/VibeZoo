// Tier 2 -- SEC-4 hostile frames, Zoo Code wire quirks, SSRF matrix and
// CWE-427 behavioral check over a piped serve-stdio session (blueprint §10
// Gate 3).
#include <string>

#include "harness.hpp"
#include "mcp/mcp_stdio.hpp"

namespace {

using vztest::json;
using vztest::RpcReply;
using vztest::logf;

// Sends one raw line and reads the single reply, asserting JSON-RPC error
// code `expected`.
void expect_error(vztest::ChildSession& s, const std::string& frame, int expected,
                  const char* what) {
    if (!s.send_line(frame)) {
        VZ_CHECK_MSG(false, std::string("send failed: ") + what);
        return;
    }
    std::string line;
    if (!s.read_line(line, 15000)) {
        VZ_CHECK_MSG(false, std::string("no reply: ") + what);
        return;
    }
    const json j = json::parse(line, nullptr, false);
    if (j.is_discarded()) {
        VZ_CHECK_MSG(false, std::string("non-JSON reply: ") + what);
        return;
    }
    const bool has_error = j.contains("error") && j["error"].contains("code");
    VZ_CHECK_MSG(has_error && j["error"]["code"].get<int>() == expected,
                 std::string(what) + " -> error code " +
                     (has_error ? std::to_string(j["error"]["code"].get<int>())
                                : std::string("missing")) +
                     " (expected " + std::to_string(expected) + ")");
}

}  // namespace

int main() {
    vztest::TempDir td("tier2_boundaries");
    const std::filesystem::path home = td.sub("home");
    vztest::isolate_user_env(home);
    const std::filesystem::path exe = vztest::exe_path();
    const std::filesystem::path ws = td.sub("ws");
    vztest::write_text(ws / "stub.ts", "export function stub(): number {\n  return 1;\n}\n");

    // ---- CWE-427: fake rstrtmgr.dll in cwd must not break startup ----------
    {
        const std::filesystem::path poison = td.sub("poison");
        vztest::write_text(poison / "rstrtmgr.dll", "this is not a real DLL");
        const vztest::RunResult r = vztest::run_exe(exe, {L"--version"}, poison);
        VZ_CHECK_MSG(r.exit_code == 0,
                     "runs with poisoned cwd containing fake rstrtmgr.dll (exit " +
                         std::to_string(r.exit_code) + ")");
        logf("[tier2] CWE-427 poisoned-cwd --version: %lld ms\n", r.ms);
    }

    // ---- FIX-075 / FIX-006 / FIX-021: direct wire-strictness + cap tests --
    {
        vibezoo::mcp::ServerContext ctx;
        vibezoo::mcp::StdioServer server(ctx);

        // Error-code helper: parses the NDJSON line handle_frame returns.
        auto err_code = [](const std::optional<std::string>& line) -> int {
            if (!line) return 1;  // nullopt must not happen for these frames
            const json j = json::parse(*line, nullptr, false);
            if (j.is_discarded() || !j.contains("error") || !j["error"].contains("code")) return 0;
            return j["error"]["code"].get<int>();
        };

        // jsonrpc must be exactly "2.0" -> -32600.
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"1.0\",\"id\":1,\"method\":\"ping\"}")) == -32600,
                     "jsonrpc:1.0 -> -32600");
        // Missing jsonrpc field -> -32600.
        VZ_CHECK_MSG(err_code(server.handle_frame("{\"id\":2,\"method\":\"ping\"}")) == -32600,
                     "missing jsonrpc -> -32600");
        // id null / bool / object / array -> -32600 (string|integer only).
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"2.0\",\"id\":null,\"method\":\"ping\"}")) == -32600,
                     "id:null -> -32600");
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"2.0\",\"id\":true,\"method\":\"ping\"}")) == -32600,
                     "id:true -> -32600");
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"2.0\",\"id\":{\"a\":1},\"method\":\"ping\"}")) == -32600,
                     "id:object -> -32600");
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"2.0\",\"id\":[5],\"method\":\"ping\"}")) == -32600,
                     "id:array -> -32600");
        // params present but not an object -> -32602 (never a silent {}).
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\",\"params\":[1,2]}")) ==
                         -32602,
                     "params:[1,2] -> -32602");
        // Whitespace-only frames are ignored (no response).
        VZ_CHECK_MSG(!server.handle_frame("   \t  "), "whitespace-only frame -> nullopt");
        VZ_CHECK_MSG(!server.handle_frame("\r\n"), "CRLF-only frame -> nullopt");
        // Nested DOM node cap: 250k numbers inside params -> -32602.
        {
            std::string frame =
                "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"ping\",\"params\":{\"a\":[";
            frame.reserve(frame.size() + 600000);
            for (int i = 0; i < 250000; ++i) {
                frame += "1";
                if (i != 249999) frame += ',';
            }
            frame += "]}}";
            VZ_CHECK_MSG(err_code(server.handle_frame(frame)) == -32602,
                         "250k-node nested array -> -32602");
        }
        // Non-string clientInfo.name/version -> -32602 (not -32603).
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"initialize\",\"params\":"
                         "{\"protocolVersion\":\"2025-11-25\",\"clientInfo\":{\"name\":123,"
                         "\"version\":\"1\"}}}")) == -32602,
                     "clientInfo.name=123 -> -32602");
        // Unknown key in tools/call params -> -32602.
        VZ_CHECK_MSG(err_code(server.handle_frame(
                         "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":"
                         "{\"name\":\"vz_audit\",\"bogus\":1}}")) == -32602,
                     "tools/call unknown param key -> -32602");
        // FIX-006: initialize declares tools + prompts capabilities.
        {
            const auto line = server.handle_frame(
                "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"initialize\",\"params\":"
                "{\"protocolVersion\":\"2025-11-25\",\"clientInfo\":{\"name\":\"t\","
                "\"version\":\"1\"}}}");
            VZ_CHECK_MSG(line.has_value(), "initialize answered");
            if (line) {
                const json j = json::parse(*line, nullptr, false);
                VZ_CHECK_MSG(!j.is_discarded() && j.contains("result") &&
                                 j["result"].contains("capabilities") &&
                                 j["result"]["capabilities"].contains("tools") &&
                                 j["result"]["capabilities"]["tools"].is_object() &&
                                 j["result"]["capabilities"].contains("prompts") &&
                                 j["result"]["capabilities"].contains("resources"),
                             "initialize capabilities.tools/prompts/resources present");
            }
        }

        // ---- FIX-021: 4 MiB cap convergence proofs (direct serialize) ------
        const std::size_t kCap = 4u * 1024u * 1024u;
        // (a) Oscillation simulation: 2 MiB backslashes (escape to 4 MiB) +
        // 2.5 MiB plain text (~6.5 MiB dumped) must converge <= 4 MiB.
        {
            vibezoo::mcp::ToolResult tr;
            tr.text.reserve(4u * 1024u * 1024u + 512u * 1024u);
            tr.text.append(2u * 1024u * 1024u, '\\');
            tr.text.append(2u * 1024u * 1024u + 512u * 1024u, 'a');
            const std::string line =
                vibezoo::mcp::serialize_tool_result(vibezoo::mcp::json(1), tr);
            VZ_CHECK_MSG(line.size() <= kCap,
                         "oscillation sim dumps <= 4 MiB (got " +
                             std::to_string(line.size()) + ")");
            const json j = json::parse(line, nullptr, false);
            VZ_CHECK_MSG(!j.is_discarded() && j["result"]["content"][0].contains("text"),
                         "oscillation sim reply parses");
            if (!j.is_discarded()) {
                const std::string& out = j["result"]["content"][0]["text"].get<std::string>();
                // Converged inside the budget loop (real content retained),
                // not via the "[output truncated]" nuke fallback.
                VZ_CHECK_MSG(out.size() > 1024u * 1024u,
                             "oscillation sim retains >1 MiB of text (loop converged, got " +
                                 std::to_string(out.size()) + ")");
                VZ_CHECK_MSG(out.find("[truncated]") != std::string::npos,
                             "oscillation sim marks truncation");
            }
        }
        // (b) 3.5 MiB quote-filled text (doubles on escape, >7 MiB dumped).
        {
            vibezoo::mcp::ToolResult tr;
            tr.text.assign(3u * 1024u * 1024u + 512u * 1024u, '"');
            const std::string line =
                vibezoo::mcp::serialize_tool_result(vibezoo::mcp::json(2), tr);
            VZ_CHECK_MSG(line.size() <= kCap,
                         "quote-filled 3.5 MiB text dumps <= 4 MiB (got " +
                             std::to_string(line.size()) + ")");
            const json j = json::parse(line, nullptr, false);
            if (!j.is_discarded()) {
                const std::string& out = j["result"]["content"][0]["text"].get<std::string>();
                VZ_CHECK_MSG(out.size() > 64u * 1024u,
                             "quote-filled sim retains content (got " +
                                 std::to_string(out.size()) + ")");
            } else {
                VZ_CHECK_MSG(false, "quote-filled sim reply parses");
            }
        }
        // (c) 4.2 MiB image_base64: the image block is dropped FIRST, with a
        // note appended to the text; total response <= 4 MiB.
        {
            vibezoo::mcp::ToolResult tr;
            tr.text = "caption text";
            tr.image_base64 = std::string(4u * 1024u * 1024u + 200u * 1024u, 'A');
            tr.image_mime = "image/png";
            const std::string line =
                vibezoo::mcp::serialize_tool_result(vibezoo::mcp::json(3), tr);
            VZ_CHECK_MSG(line.size() <= kCap,
                         "4.2 MiB image response dumps <= 4 MiB (got " +
                             std::to_string(line.size()) + ")");
            VZ_CHECK_MSG(line.find("\"image\"") == std::string::npos,
                         "image block dropped from payload");
            const json j = json::parse(line, nullptr, false);
            VZ_CHECK_MSG(!j.is_discarded() && j["result"]["content"].is_array() &&
                             j["result"]["content"].size() == 1 &&
                             j["result"]["content"][0]["type"] == "text",
                         "content has only the text block after image drop");
            if (!j.is_discarded()) {
                const std::string& out = j["result"]["content"][0]["text"].get<std::string>();
                VZ_CHECK_MSG(
                    out.find("[inline image omitted: response exceeded 4 MiB cap]") !=
                        std::string::npos,
                    "image-omitted note appended to text");
                VZ_CHECK_MSG(out.find("caption text") == 0, "original text preserved");
            }
        }
        logf("[tier2] direct strictness + 4 MiB cap proofs done\n");
    }

    std::string spawn_error;
    vztest::EnvOverrides env = {
        {L"USERPROFILE", home.wstring()},
        {L"VIBEZOO_HOME", home.wstring()},
        {L"APPDATA", (home / L"AppData" / L"Roaming").wstring()},
    };
    auto session = vztest::ChildSession::spawn(exe, {L"serve-stdio"}, ws, env, &spawn_error);
    VZ_CHECK_MSG(session != nullptr, "spawn serve-stdio: " + spawn_error);
    if (!session) return vztest::report("tier2_boundaries");
    vztest::ChildSession& s = *session;

    std::string err;
    VZ_CHECK_MSG(vztest::do_initialize(s, 1, &err), "initialize: " + err);

    // ---- hostile frames ----------------------------------------------------
    // 9 MiB line (over the 8 MiB cap) -> -32700, then the server must still
    // answer a ping.
    {
        vztest::Stopwatch sw;
        const std::string big(9u * 1024u * 1024u, 'x');
        VZ_CHECK_MSG(s.send_raw(big + "\n"), "send 9 MiB line");
        std::string line;
        VZ_CHECK_MSG(s.read_line(line, 30000), "9 MiB line reply");
        const json j = json::parse(line, nullptr, false);
        VZ_CHECK_MSG(!j.is_discarded() && j.contains("error") &&
                         j["error"]["code"].get<int>() == -32700,
                     "9 MiB line -> -32700");
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 2},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"),
                     "server answers ping after oversized frame");
        logf("[tier2] 9 MiB oversized frame: %lld ms\n", sw.elapsed_ms());
    }

    // 200k-deep nesting -> -32700 (pre-DOM depth scan).
    {
        const std::string deep = std::string(200000, '[') + std::string(200000, ']');
        expect_error(s, deep, -32700, "200k-deep nesting");
    }

    // NUL byte smuggling -> -32700.
    {
        const char raw[] = "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}\0smuggled";
        expect_error(s, std::string(raw, sizeof(raw) - 1), -32700, "NUL byte frame");
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 4},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"), "ping after NUL frame");
    }

    // Boundary frames: a line whose LF lands exactly on the 64 KiB getline
    // boundary used to be misread as "continues" (false NUL error + the next
    // frame silently merged). Every size here must parse and be answered.
    {
        auto ping_frame_of_size = [](std::size_t total, int id) {
            const std::string head = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                                     ",\"method\":\"ping\",\"params\":{\"pad\":\"";
            const std::string tail = "\"}}";
            std::string frame = head + tail;
            if (frame.size() > total) return std::string();
            frame.insert(head.size(), std::string(total - head.size() - tail.size(), 'a'));
            return frame;
        };
        const std::size_t kSizes[] = {65534, 65535, 65536, 131069, 131070};
        int id = 500;
        for (const std::size_t size : kSizes) {
            const std::string frame = ping_frame_of_size(size, id);
            VZ_CHECK_MSG(frame.size() == size,
                         "built frame of exactly " + std::to_string(size) + " bytes");
            if (!s.send_line(frame)) {
                VZ_CHECK_MSG(false, "send boundary frame " + std::to_string(size));
                continue;
            }
            std::string line;
            if (!s.read_line(line, 15000)) {
                VZ_CHECK_MSG(false, "no reply for boundary frame " + std::to_string(size));
                continue;
            }
            const json j = json::parse(line, nullptr, false);
            const bool ok = !j.is_discarded() && j.contains("result") && j.contains("id") &&
                            j["id"].is_number_integer() && j["id"].get<int>() == id;
            VZ_CHECK_MSG(ok, "boundary frame " + std::to_string(size) + " answered with id " +
                                 std::to_string(id) + ": " + line.substr(0, 160));
            ++id;
        }
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 600},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"), "ping after boundary frames");
    }

    // 8 MiB + 1 frame (valid JSON, over the cap) -> -32700, then a ping.
    {
        const std::size_t total = 8388609;  // kMaxInputFrameBytes + 1
        std::string frame = "{\"jsonrpc\":\"2.0\",\"id\":601,\"method\":\"ping\",\"p\":\"";
        frame += std::string(total - frame.size() - 2, 'a');
        frame += "\"}";
        VZ_CHECK_MSG(frame.size() == total, "oversized boundary frame is 8 MiB + 1");
        VZ_CHECK_MSG(s.send_raw(frame + "\n"), "send 8 MiB + 1 frame");
        std::string line;
        VZ_CHECK_MSG(s.read_line(line, 30000), "8 MiB + 1 frame reply");
        const json j = json::parse(line, nullptr, false);
        VZ_CHECK_MSG(!j.is_discarded() && j.contains("error") &&
                         j["error"]["code"].get<int>() == -32700,
                     "8 MiB + 1 frame -> -32700: " + line.substr(0, 160));
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 602},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"), "ping after 8 MiB + 1 frame");
    }

    // initialize with a non-string clientInfo.name must not kill the server.
    {
        expect_error(s,
                     "{\"jsonrpc\":\"2.0\",\"id\":603,\"method\":\"initialize\",\"params\":"
                     "{\"protocolVersion\":\"2025-11-25\",\"clientInfo\":{\"name\":123,"
                     "\"version\":null}}}",
                     -32602, "initialize clientInfo.name=123");
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 604},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"),
                     "server survives non-string clientInfo");
    }

    // ---- FIX-075: JSON-RPC 2.0 strictness over the live pipe --------------
    {
        expect_error(s, "{\"jsonrpc\":\"1.0\",\"id\":610,\"method\":\"ping\"}", -32600,
                     "jsonrpc:1.0");
        expect_error(s, "{\"jsonrpc\":\"2.0\",\"id\":null,\"method\":\"ping\"}", -32600,
                     "id:null");
        expect_error(s, "{\"jsonrpc\":\"2.0\",\"id\":true,\"method\":\"ping\"}", -32600,
                     "id:true");
        expect_error(s,
                     "{\"jsonrpc\":\"2.0\",\"id\":611,\"method\":\"ping\",\"params\":[1,2]}",
                     -32602, "params:[1,2]");
        // 250k-node nested array inside params -> -32602 (total node cap).
        {
            std::string frame =
                "{\"jsonrpc\":\"2.0\",\"id\":612,\"method\":\"ping\",\"params\":{\"a\":[";
            frame.reserve(frame.size() + 600000);
            for (int i = 0; i < 250000; ++i) {
                frame += "1";
                if (i != 249999) frame += ',';
            }
            frame += "]}}";
            expect_error(s, frame, -32602, "250k-node nested array");
        }
        // Whitespace-only frame is ignored: the next ping must still answer.
        VZ_CHECK_MSG(s.send_line("   \t "), "send whitespace-only frame");
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 613},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"),
                     "ping after whitespace-only frame (no reply to whitespace)");
    }

    // Post-parse width cap: a 300k-element array -> -32602 (not a crash/OOM).
    {
        std::string frame = "[";
        frame.reserve(4u * 1024u * 1024u);
        for (int i = 0; i < 300000; ++i) {
            frame += "{\"k\":123456}";
            if (i != 299999) frame += ',';
        }
        frame += ']';
        expect_error(s, frame, -32602, "300k-element array");
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 605},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"), "ping after 300k-element array");
    }

    // vz_whiteboard(draw) with 20000-deep nesting inside the commands STRING
    // (the wire pre-scan is string-aware and blind to it) -> clean isError.
    {
        std::string deep_commands = "[{\"type\":\"rect\",\"props\":{\"x\":";
        deep_commands += std::string(20000, '[');
        deep_commands += std::string(20000, ']');
        deep_commands += "}}]";
        RpcReply r = vztest::tool_call(s, 606, "vz_whiteboard",
                                       {{"action", "draw"}, {"commands", deep_commands}});
        VZ_CHECK_MSG(vztest::result_is_error(r),
                     "20000-deep whiteboard commands -> isError: " +
                         vztest::result_text(r).substr(0, 200));
        RpcReply ping = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                  {"id", 607},
                                                  {"method", "ping"}});
        VZ_CHECK_MSG(ping.ok && ping.msg.contains("result"),
                     "server survives 20000-deep whiteboard payload");
    }

    // Batch array -> -32600.
    expect_error(s, "[{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"ping\"}]", -32600, "batch array");

    // Unknown method -> -32601.
    expect_error(s, "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"bogus/method\"}", -32601,
                 "unknown method");

    // Unknown tool -> -32602 (or isError; assert consistent non-crash shape).
    {
        const std::string frame =
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":"
            "{\"name\":\"vz_not_a_tool\",\"arguments\":{}}}";
        if (!s.send_line(frame)) {
            VZ_CHECK_MSG(false, "send unknown tool frame");
        } else {
            std::string line;
            VZ_CHECK_MSG(s.read_line(line, 15000), "unknown tool reply");
            const json j = json::parse(line, nullptr, false);
            VZ_CHECK_MSG(!j.is_discarded(), "unknown tool reply is JSON");
            if (!j.is_discarded()) {
                const bool rpc_error =
                    j.contains("error") && j["error"].value("code", 0) == -32602;
                const bool tool_error =
                    j.contains("result") && j["result"].value("isError", false);
                VZ_CHECK_MSG(rpc_error || tool_error,
                             "unknown tool -> -32602 or isError: " + line.substr(0, 200));
            }
        }
    }

    // Zoo Code list quirks: empty collections + ping.
    auto expect_empty_list = [&](const char* method, const char* key, int id) {
        RpcReply r = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                               {"id", id},
                                               {"method", method},
                                               {"params", json::object()}});
        VZ_CHECK_MSG(r.ok && r.msg.contains("result") && r.msg["result"].contains(key) &&
                         r.msg["result"][key].is_array() && r.msg["result"][key].empty(),
                     std::string(method) + " -> empty " + key);
    };
    // resources/list exposes exactly the bundled search-tool-discipline skill.
    {
        RpcReply r = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                               {"id", 8},
                                               {"method", "resources/list"},
                                               {"params", json::object()}});
        VZ_CHECK_MSG(r.ok && r.msg.contains("result") && r.msg["result"].contains("resources") &&
                         r.msg["result"]["resources"].is_array() &&
                         r.msg["result"]["resources"].size() == 1 &&
                         r.msg["result"]["resources"][0].value("uri", "") ==
                             "skill://search-tool-discipline/SKILL.md",
                     "resources/list -> exactly the bundled skill resource");
    }
    expect_empty_list("resources/templates/list", "resourceTemplates", 9);
    expect_empty_list("prompts/list", "prompts", 10);
    {
        RpcReply r = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                               {"id", 11},
                                               {"method", "ping"}});
        VZ_CHECK_MSG(r.ok && r.msg.contains("result") && r.msg["result"].is_object() &&
                         r.msg["result"].empty(),
                     "ping -> {}");
    }

    // ---- SSRF matrix (all must be isError) --------------------------------
    const char* const kBlocked[] = {"http://127.0.0.1/x",
                                    "http://localhost/x",
                                    "http://169.254.169.254/latest/meta-data/",
                                    "http://10.0.0.1/",
                                    "http://172.16.0.1/",
                                    "http://192.168.1.1/",
                                    "http://[::1]/",
                                    "file:///etc/passwd"};
    int matrix_id = 20;
    for (const char* url : kBlocked) {
        RpcReply r = vztest::tool_call(s, matrix_id++, "vz_web",
                                       {{"action", "fetch"}, {"url", url}});
        VZ_CHECK_MSG(vztest::result_is_error(r),
                     std::string("SSRF blocked: ") + url + " -> " +
                         vztest::result_text(r).substr(0, 160));
    }
    logf("[tier2] SSRF matrix (8 URLs) done\n");

    // ---- EOF teardown + stderr hygiene ------------------------------------
    {
        vztest::Stopwatch eof;
        s.close_stdin();
        long long code = -1;
        const bool exited = s.wait_exit(500, &code);
        const long long ms = eof.elapsed_ms();
        VZ_CHECK_MSG(exited, "exited after stdin EOF");
        VZ_CHECK_MSG(code == 0, "exit code 0 on EOF");
        VZ_CHECK_MSG(ms < 500, "EOF teardown < 500ms (got " + std::to_string(ms) + " ms)");
        logf("[tier2] EOF teardown: %lld ms, code %lld\n", ms, code);

        const std::string stderr_text = s.stderr_text();
        std::size_t bad_bytes = 0;
        for (std::size_t p = 0; p < stderr_text.size();) {
            const std::size_t nl = stderr_text.find('\n', p);
            const std::string line = stderr_text.substr(
                p, nl == std::string::npos ? std::string::npos : nl - p);
            if (!line.empty() && line.find("INFO") == std::string::npos) {
                bad_bytes += line.size() + 1;
                logf("[tier2] non-INFO stderr: %s\n", line.c_str());
            }
            if (nl == std::string::npos) break;
            p = nl + 1;
        }
        VZ_CHECK_MSG(bad_bytes == 0,
                     "0 non-INFO stderr bytes (got " + std::to_string(bad_bytes) + ")");
    }

    return vztest::report("tier2_boundaries");
}
