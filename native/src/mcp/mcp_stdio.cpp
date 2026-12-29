// VibeZoo native -- MCP stdio wire engine implementation (blueprint §3.2/§3.3).
#include "mcp/mcp_stdio.hpp"

#include <string>
#include <string_view>
#include <vector>

#include "mcp/skill_embedded.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/debug_log.hpp"
#include "platform/platform.hpp"

namespace vibezoo::mcp {

namespace {

// Concise, LLM-facing capability summary (initialize.instructions).
constexpr std::string_view kInstructions =
    "VibeZoo native C++20 server: exactly 6 vz_* tools. vz_code_graph: Tree-sitter "
    "AST outline, references, call_graph, dependencies, impact (refactor blast "
    "radius). vz_refactor: transactional multi-file SEARCH/REPLACE patch and "
    "AST-safe rename_symbol (dry_run default). vz_audit: file/diff complexity, "
    "entropy secret scan, optional linter. vz_whiteboard: draw/read visual "
    "canvas and native screen capture via VS Code IPC files. vz_inspect_file: "
    "multimodal file/image/document analysis. vz_web: SSRF-hardened web "
    "search and page fetch. Workspace root = process cwd (Zoo Code sets it to "
    "workspaceFolders[0]); all file access is confined to it. Before using any "
    "vz_* tool (especially vz_web search/fetch), read the bundled skill resource "
    "skill://search-tool-discipline/SKILL.md and follow it. It defines the "
    "mandatory Exa result budget (max_results: 10 for engine \"exa\"/\"auto\"; "
    "\"ddg\" exempt), the untrusted-content guard, and the search discipline "
    "rules.";

// Read-only MCP resource: the bundled search-tool-discipline skill.
constexpr std::string_view kSkillResourceUri = "skill://search-tool-discipline/SKILL.md";
constexpr std::string_view kSkillResourceName = "search-tool-discipline";
constexpr std::string_view kSkillResourceDescription =
    "Prevents tool abuse and hallucination during research source discovery "
    "(web search, GitHub/HF MCP, document and corpus search). Enforces simple "
    "queries, narrow-first targeting, and prevents blind retries.";

bool is_supported_protocol(std::string_view v) {
    for (const std::string_view p : kSupportedProtocols) {
        if (p == v) return true;
    }
    return false;
}

// UTF-8 codepoint-safe truncation (never splits a multi-byte sequence).
std::string truncate_utf8_bytes(std::string_view text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return std::string(text);
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) --cut;
    return std::string(text.substr(0, cut));
}

json make_error_response(const json& id, int code, std::string_view message) {
    json err = json::object();
    err["jsonrpc"] = "2.0";
    err["id"] = id.is_null() || id.is_number_integer() || id.is_string() ? id : json(nullptr);
    json e = json::object();
    e["code"] = code;
    e["message"] = message;
    err["error"] = e;
    return err;
}

json make_result_response(const json& id, json result) {
    json out = json::object();
    out["jsonrpc"] = "2.0";
    out["id"] = id;
    out["result"] = std::move(result);
    return out;
}

json id_of(const json& msg) {
    const auto it = msg.find("id");
    if (it == msg.end()) return json(nullptr);
    if (it->is_number_integer() || it->is_string() || it->is_null()) return *it;
    return json(nullptr);
}

// Iterative total-node count (FIX-075): the top-level width cap alone is
// bypassable via {"params":{"a":[...1M items...]}}; dump()/recursion would
// overflow the stack on a deep DOM, so this walks with an explicit stack.
bool json_total_nodes_within(const json& value, std::size_t max_nodes) {
    std::size_t count = 0;
    std::vector<const json*> stack;
    stack.push_back(&value);
    while (!stack.empty()) {
        const json* node = stack.back();
        stack.pop_back();
        if (++count > max_nodes) return false;
        if (node->is_structured()) {
            for (const json& child : *node) stack.push_back(&child);
        }
    }
    return true;
}

// Dumps a response exactly once; the resulting NDJSON line travels to stdout
// as-is (FIX-075: no second dump in run()).
std::string dump_line(const json& value) {
    return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool is_ws_only(std::string_view s) {
    return s.find_first_not_of(" \t\r\n\v\f") == std::string_view::npos;
}

// JSON-RPC 2.0 request id: MCP allows string | integer only (FIX-075).
// null/bool/float/object/array are Invalid Request.
bool id_is_valid_request_id(const json& id) {
    return id.is_string() || id.is_number_integer();
}

// FIX-086: builds the structured debug-log entry for one handled message.
// Only the fixed field set (method/tool/action/duration/workspace_key/
// is_error/error_code) is recorded: never arguments, bodies, or secrets.
debug_log::Entry debug_entry_for(const json& msg, const std::optional<json>& response,
                                 std::int64_t started_ms, const ServerContext& ctx) {
    debug_log::Entry e;
    e.duration_ms = platform::now_epoch_ms() - started_ms;
    e.workspace_key = debug_log::workspace_key(ctx.workspace_root);
    if (msg.is_object()) {
        const auto method_it = msg.find("method");
        if (method_it != msg.end() && method_it->is_string()) {
            e.method = method_it->get<std::string>();
        }
        const auto params_it = msg.find("params");
        if (e.method == "tools/call" && params_it != msg.end() && params_it->is_object()) {
            const auto name_it = params_it->find("name");
            if (name_it != params_it->end() && name_it->is_string()) {
                e.tool = name_it->get<std::string>();
            }
            const auto args_it = params_it->find("arguments");
            if (args_it != params_it->end() && args_it->is_object()) {
                const auto action_it = args_it->find("action");
                if (action_it != args_it->end() && action_it->is_string()) {
                    e.action = action_it->get<std::string>();
                }
            }
        }
    }
    if (response && response->is_object()) {
        const auto err_it = response->find("error");
        if (err_it != response->end() && err_it->is_object()) {
            e.is_error = true;
            const auto code_it = err_it->find("code");
            if (code_it != err_it->end() && code_it->is_number_integer()) {
                e.error_code = "rpc:" + std::to_string(code_it->get<int>());
            } else {
                e.error_code = "rpc_error";
            }
        }
        const auto res_it = response->find("result");
        if (res_it != response->end() && res_it->is_object()) {
            const auto iserr = res_it->find("isError");
            if (iserr != res_it->end() && iserr->is_boolean() && iserr->get<bool>()) {
                e.is_error = true;
                if (e.error_code.empty()) e.error_code = "tool_error";
            }
        }
    }
    return e;
}

}  // namespace

// ---------------------------------------------------------------------------
// Serializes a ToolResult into the full JSON-RPC response envelope with a
// single dump, enforcing the ZC-8 4 MiB cap on the final payload (FIX-021):
//   (a) the text budget only ever shrinks (monotonic current_budget -- never
//       recomputed from the original text size, so the loop cannot oscillate);
//   (b) over the cap the image block is dropped FIRST and a note appended;
//   (c) text-only overflow shrinks per pass by excess + 256 (or halves),
//       UTF-8 safe, with "[output truncated]" as the final fallback.
std::string serialize_tool_result(const json& id, const ToolResult& tr) {
    json content = json::array();
    json text_item = json::object();
    text_item["type"] = "text";
    text_item["text"] = tr.text;
    content.push_back(text_item);
    if (tr.image_base64) {
        json img = json::object();
        img["type"] = "image";
        img["data"] = *tr.image_base64;
        img["mimeType"] = tr.image_mime;
        content.push_back(img);
    }
    json result = json::object();
    result["content"] = std::move(content);
    if (tr.is_error) result["isError"] = true;
    json response = make_result_response(id, std::move(result));

    std::string dumped = dump_line(response);
    std::size_t current_budget = tr.text.size();  // monotonic: shrinks only
    std::string image_note;                      // set once the image is dropped
    bool image_dropped = false;
    for (int pass = 0; dumped.size() > kMaxResponseBytes && pass < 8; ++pass) {
        const std::size_t excess = dumped.size() - kMaxResponseBytes;
        if (!image_dropped && tr.image_base64) {
            // (b) drop the image block first, keep the text (plus a note).
            json& blocks = response["result"]["content"];
            for (auto it = blocks.begin(); it != blocks.end(); ++it) {
                if (it->is_object() && it->value("type", "") == "image") {
                    blocks.erase(it);
                    break;
                }
            }
            image_dropped = true;
            image_note = "\n[inline image omitted: response exceeded 4 MiB cap]";
            response["result"]["content"][0]["text"] = tr.text + image_note;
            dumped = dump_line(response);
            continue;  // re-measure before touching the text budget
        }
        // (c) monotonic shrink: never grows, so the loop cannot oscillate.
        current_budget = current_budget > excess + 256 ? current_budget - excess - 256
                                                       : current_budget / 2;
        if (current_budget < 256) {
            response["result"]["content"][0]["text"] = "[output truncated]";
        } else {
            response["result"]["content"][0]["text"] =
                truncate_utf8_bytes(tr.text, current_budget) + image_note +
                "\n...[truncated]";
        }
        dumped = dump_line(response);
    }
    if (dumped.size() > kMaxResponseBytes) {
        // Final fallback: always < 256 B, so the envelope fits the cap.
        response["result"]["content"][0]["text"] = "[output truncated]";
        dumped = dump_line(response);
    }
    return dumped;
}

// ---------------------------------------------------------------------------
bool json_nesting_within(std::string_view raw, std::size_t max_depth) {
    std::size_t depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char c : raw) {
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        switch (c) {
            case '"':
                in_string = true;
                break;
            case '{':
            case '[':
                if (++depth > max_depth) return false;
                break;
            case '}':
            case ']':
                if (depth > 0) --depth;
                break;
            default:
                break;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
bool json_dom_depth_within(const json& value, std::size_t max_depth) {
    struct Pending {
        const json* node;
        std::size_t depth;
    };
    std::vector<Pending> stack;
    stack.push_back({&value, 1});
    while (!stack.empty()) {
        const Pending top = stack.back();
        stack.pop_back();
        if (top.depth > max_depth) return false;
        if (!top.node->is_structured()) continue;
        for (const json& child : *top.node) {
            stack.push_back({&child, top.depth + 1});
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
FrameReader::FrameReader(std::istream& in, std::size_t max_bytes)
    : in_(in), max_bytes_(max_bytes) {}

FrameReader::ReadOutcome FrameReader::next() {
    std::string payload;
    std::streambuf* sb = in_.rdbuf();
    bool oversized = false;

    // Frames are delimited by a single LF, detected on the byte itself (never
    // by gcount arithmetic), so a line ending exactly on a buffer boundary or
    // at EOF cannot desync the next frame. sbumpc() refills the stream buffer
    // in blocks and only blocks when the next byte has not arrived yet.
    for (;;) {
        const int ch = sb->sbumpc();
        if (ch == std::char_traits<char>::eof()) {
            if (payload.empty() && !oversized) return {Status::Eof, {}};
            break;  // EOF terminates the final frame
        }
        if (ch == '\n') {
            if (oversized) return {Status::Oversized, {}};
            if (!payload.empty() && payload.back() == '\r') payload.pop_back();
            return {Status::Frame, std::move(payload)};
        }
        if (oversized) continue;
        payload.push_back(static_cast<char>(ch));
        if (payload.size() > max_bytes_) {
            oversized = true;
            payload.clear();  // keep the buffer, drop the bytes
        }
    }

    if (oversized) return {Status::Oversized, {}};
    if (!payload.empty() && payload.back() == '\r') payload.pop_back();
    return {Status::Frame, std::move(payload)};
}

// ---------------------------------------------------------------------------
StdioServer::StdioServer(ServerContext& ctx) : ctx_(ctx) {}

std::optional<std::string> StdioServer::handle_frame(std::string_view raw_frame) {
    // Blank and whitespace-only frames are ignored (FIX-075).
    if (raw_frame.empty() || is_ws_only(raw_frame)) return std::nullopt;

    // SEC-4 #3: NUL-byte smuggling, rejected before json::parse.
    if (raw_frame.find('\0') != std::string_view::npos) {
        return dump_line(make_error_response(json(nullptr), -32700, "Parse error: NUL byte in frame"));
    }

    // SEC-4 #4: pre-DOM nesting depth scan (string-aware).
    if (!json_nesting_within(raw_frame, kMaxFrameDepth)) {
        return dump_line(make_error_response(json(nullptr), -32700, "Parse error: nesting depth exceeded"));
    }

    json msg;
    try {
        msg = json::parse(raw_frame);
    } catch (const std::exception&) {
        return dump_line(make_error_response(json(nullptr), -32700, "Parse error: invalid JSON"));
    }

    // SEC-4 #6: post-parse DOM width cap (an 8 MiB frame of ~1M tiny objects
    // would otherwise balloon RSS). Checked before the batch rule so callers
    // get a precise "too many" error.
    if (msg.is_structured() && msg.size() > kMaxTopLevelChildren) {
        return dump_line(make_error_response(id_of(msg), -32602,
                                             "Invalid params: too many top-level items"));
    }

    // FIX-075: total DOM node cap. The width check above only sees the top
    // level; {"params":{"a":[...250k...]}} bypasses it. Iterative count,
    // -32602 Invalid params.
    if (msg.is_structured() && !json_total_nodes_within(msg, kMaxTotalJsonNodes)) {
        return dump_line(make_error_response(id_of(msg), -32602,
                                             "Invalid params: too many total JSON nodes"));
    }

    // SEC-4 #5: batch rejection (top-level arrays / primitives).
    if (!msg.is_object()) {
        return dump_line(make_error_response(json(nullptr), -32600, "Invalid Request: batches are not supported"));
    }

    // FIX-075: JSON-RPC 2.0 version pin -- anything but the exact string
    // "2.0" (including a missing field) is Invalid Request.
    {
        const auto jv = msg.find("jsonrpc");
        if (jv == msg.end() || !jv->is_string() || jv->get<std::string>() != "2.0") {
            return dump_line(make_error_response(id_of(msg), -32600,
                                                 "Invalid Request: jsonrpc must be \"2.0\""));
        }
    }

    // FIX-075: request id must be string | integer (null/bool/float/object/
    // array rejected). Notifications carry no id and are handled later.
    {
        const auto id_it = msg.find("id");
        if (id_it != msg.end() && !id_is_valid_request_id(*id_it)) {
            return dump_line(make_error_response(json(nullptr), -32600,
                                                 "Invalid Request: id must be a string or integer"));
        }
    }

    // No client-controlled field may terminate the process: any json type
    // error or other exception inside dispatch becomes a -32603 reply.
    // FIX-086: when VIBEZOO_DEBUG=1, every handled message emits one JSONL
    // entry to <VIBEZOO_HOME>/logs/mcp.jsonl (file-only, never stdout/stderr).
    const std::int64_t started_ms = platform::now_epoch_ms();
    try {
        std::optional<std::string> line = handle_message(msg);
        if (ctx_.debug) {
            // The line is the single dump; parse it back only for the log
            // entry (debug mode is opt-in, so the cost is bounded).
            std::optional<json> response;
            if (line) {
                json parsed = json::parse(*line, nullptr, false);
                if (!parsed.is_discarded()) response = std::move(parsed);
            }
            debug_log::emit(debug_entry_for(msg, response, started_ms, ctx_));
        }
        return line;
    } catch (const json::exception& e) {
        if (ctx_.debug) {
            debug_log::Entry entry = debug_entry_for(msg, std::nullopt, started_ms, ctx_);
            entry.is_error = true;
            entry.error_code = "exception";
            debug_log::emit(entry);
        }
        return dump_line(make_error_response(id_of(msg), -32603,
                                             std::string("Internal error: ") + e.what()));
    } catch (const std::exception& e) {
        if (ctx_.debug) {
            debug_log::Entry entry = debug_entry_for(msg, std::nullopt, started_ms, ctx_);
            entry.is_error = true;
            entry.error_code = "exception";
            debug_log::emit(entry);
        }
        return dump_line(make_error_response(id_of(msg), -32603,
                                             std::string("Internal error: ") + e.what()));
    } catch (...) {
        if (ctx_.debug) {
            debug_log::Entry entry = debug_entry_for(msg, std::nullopt, started_ms, ctx_);
            entry.is_error = true;
            entry.error_code = "exception";
            debug_log::emit(entry);
        }
        return dump_line(make_error_response(id_of(msg), -32603, "Internal error"));
    }
}

std::optional<std::string> StdioServer::handle_message(const json& msg) {
    const auto method_it = msg.find("method");
    if (method_it == msg.end() || !method_it->is_string()) {
        return dump_line(make_error_response(id_of(msg), -32600, "Invalid Request: missing method"));
    }
    const std::string method = method_it->get<std::string>();

    // Notifications never get a response (blank lines are filtered earlier).
    if (method.rfind("notifications/", 0) == 0) return std::nullopt;

    const bool has_id = msg.find("id") != msg.end();
    if (!has_id) return std::nullopt;  // cannot respond without an id

    const json id = id_of(msg);
    const auto params_it = msg.find("params");
    // FIX-075: params present but not an object is -32602, never a silent {}.
    if (params_it != msg.end() && !params_it->is_object()) {
        return dump_line(make_error_response(
            id, -32602, "Invalid params: params must be an object"));
    }
    const json params = params_it != msg.end() ? *params_it : json::object();

    if (method == "initialize") {
        std::string protocol(kDefaultProtocolVersion);
        const auto pv = params.find("protocolVersion");
        if (pv != params.end() && pv->is_string() &&
            is_supported_protocol(pv->get_ref<const std::string&>())) {
            protocol = pv->get<std::string>();
        }
        ctx_.protocol_version = protocol;
        const auto ci = params.find("clientInfo");
        if (ci != params.end() && ci->is_object()) {
            // Client-supplied fields are untrusted. A non-string name/version
            // is answered as an error instead of throwing type_error out of
            // dispatch (CWE-20: malformed client input killed the server).
            const auto name_it2 = ci->find("name");
            const auto version_it = ci->find("version");
            if ((name_it2 != ci->end() && !name_it2->is_string()) ||
                (version_it != ci->end() && !version_it->is_string())) {
                return dump_line(make_error_response(
                    id, -32602, "Invalid params: clientInfo.name/version must be strings"));
            }
            if (name_it2 != ci->end()) ctx_.client_name = name_it2->get<std::string>();
            if (version_it != ci->end()) ctx_.client_version = version_it->get<std::string>();
        }

        json result = json::object();
        result["protocolVersion"] = protocol;  // ZC-3: echo client's version
        json capabilities = json::object();
        capabilities["tools"] = json::object();     // FIX-006: tools/list + tools/call
        capabilities["resources"] = json::object(); // read-only list/read
        capabilities["prompts"] = json::object();   // prompts/list is answered
        result["capabilities"] = std::move(capabilities);
        json server_info = json::object();
        server_info["name"] = "vibezoo";
        server_info["version"] = VIBEZOO_VERSION;
        result["serverInfo"] = server_info;
        result["instructions"] = kInstructions;
        return dump_line(make_result_response(id, std::move(result)));
    }

    if (method == "ping") {
        return dump_line(make_result_response(id, json::object()));
    }

    if (method == "tools/list") {
        json result = json::object();
        json tools = json::array();
        for (const ToolDefinition& def : kToolDefinitions) {
            tools.push_back(tool_definition_to_json(def));
        }
        result["tools"] = tools;
        return dump_line(make_result_response(id, std::move(result)));
    }

    if (method == "resources/list") {
        json res = json::object();
        res["uri"] = kSkillResourceUri;
        res["name"] = kSkillResourceName;
        res["description"] = kSkillResourceDescription;
        res["mimeType"] = "text/markdown";
        json result = json::object();
        result["resources"] = json::array({std::move(res)});
        return dump_line(make_result_response(id, std::move(result)));
    }

    if (method == "resources/read") {
        const auto uri_it = params.find("uri");
        if (uri_it == params.end() || !uri_it->is_string()) {
            return dump_line(make_error_response(id, -32602, "Invalid params: missing uri"));
        }
        const std::string uri = uri_it->get<std::string>();
        if (uri != kSkillResourceUri) {
            return dump_line(make_error_response(id, -32602, "Invalid params: unknown resource uri"));
        }
        json content = json::object();
        content["uri"] = kSkillResourceUri;
        content["mimeType"] = "text/markdown";
        content["text"] = std::string(kSearchToolDisciplineSkill);
        json result = json::object();
        result["contents"] = json::array({std::move(content)});
        return dump_line(make_result_response(id, std::move(result)));
    }

    if (method == "resources/templates/list") {
        json result = json::object();
        result["resourceTemplates"] = json::array();
        return dump_line(make_result_response(id, std::move(result)));
    }

    if (method == "prompts/list") {
        json result = json::object();
        result["prompts"] = json::array();
        return dump_line(make_result_response(id, std::move(result)));
    }

    if (method == "tools/call") {
        // FIX-075: unknown params keys are rejected (schema is
        // additionalProperties:false on the wire too).
        for (auto it = params.begin(); it != params.end(); ++it) {
            const std::string& key = it.key();
            if (key != "name" && key != "arguments" && key != "_meta") {
                return dump_line(make_error_response(
                    id, -32602, "Invalid params: unknown key '" + key + "'"));
            }
        }
        const auto name_it = params.find("name");
        if (name_it == params.end() || !name_it->is_string()) {
            return dump_line(make_error_response(id, -32602, "Invalid params: missing tool name"));
        }
        const std::string name = name_it->get<std::string>();
        if (!is_known_tool(name)) {
            return dump_line(make_error_response(id, -32602, "Invalid params: unknown tool"));
        }
        json args = json::object();
        const auto args_it = params.find("arguments");
        if (args_it != params.end()) {
            if (!args_it->is_object()) {
                return dump_line(make_error_response(id, -32602, "Invalid params: arguments must be an object"));
            }
            args = *args_it;
        }

        ToolResult tr = ToolRegistry::instance().dispatch(name, args, ctx_);

        // Single dump: serialize_tool_result returns the finished NDJSON
        // envelope (FIX-075: no second dump in run()).
        return serialize_tool_result(id, tr);
    }

    return dump_line(make_error_response(id, -32601, "Method not found: " + method));
}

int StdioServer::run(std::istream& in, std::FILE* out) {
    FrameReader reader(in);
    while (true) {
        FrameReader::ReadOutcome outcome = reader.next();
        if (outcome.status == FrameReader::Status::Eof) return 0;  // ZC-1: fast teardown

        std::optional<std::string> line;
        if (outcome.status == FrameReader::Status::Oversized) {
            line = dump_line(
                make_error_response(json(nullptr), -32700, "Parse error: frame exceeds 8 MiB"));
        } else {
            line = handle_frame(outcome.payload);  // already dumped exactly once
        }
        if (!line || line->empty()) continue;  // blank/notification: keep serving

        line->push_back('\n');
        std::fwrite(line->data(), 1, line->size(), out);
        std::fflush(out);
        if (std::ferror(out) != 0) return 0;  // broken stdout pipe (ZC-1)
    }
}

}  // namespace vibezoo::mcp
