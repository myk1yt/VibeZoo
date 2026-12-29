// VibeZoo native -- MCP stdio wire engine implementation (blueprint §3.2/§3.3).
#include "mcp/mcp_stdio.hpp"

#include <string>
#include <string_view>
#include <vector>

#include "mcp/skill_embedded.hpp"
#include "mcp/tool_schemas.hpp"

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
    err["id"] = id.is_null() || id.is_number() || id.is_string() ? id : json(nullptr);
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
    if (it->is_number() || it->is_string() || it->is_null()) return *it;
    return json(nullptr);
}

// Serializes a ToolResult into the MCP result envelope (ZC-7: content-only,
// structuredContent ignored by Zoo Code) and enforces the ZC-8 4 MiB cap by
// truncating the text at a UTF-8 codepoint boundary BEFORE JSON wrapping.
std::string serialize_tool_result(const ToolResult& tr, json& out_result) {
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
    out_result = json::object();
    out_result["content"] = content;
    if (tr.is_error) out_result["isError"] = true;

    std::string dumped = out_result.dump(-1, ' ', false, json::error_handler_t::replace);
    // Escaping can inflate the payload; shrink the text until the dump fits.
    for (int pass = 0; dumped.size() > kMaxResponseBytes && pass < 8; ++pass) {
        const std::size_t excess = dumped.size() - kMaxResponseBytes;
        const std::size_t budget =
            tr.text.size() > excess + 256 ? tr.text.size() - excess - 256 : 0;
        out_result["content"][0]["text"] = budget == 0
            ? "[output truncated]"
            : truncate_utf8_bytes(tr.text, budget) + "\n...[truncated]";
        dumped = out_result.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    return dumped;
}

}  // namespace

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

std::optional<json> StdioServer::handle_frame(std::string_view raw_frame) {
    if (raw_frame.empty()) return std::nullopt;  // blank line

    // SEC-4 #3: NUL-byte smuggling, rejected before json::parse.
    if (raw_frame.find('\0') != std::string_view::npos) {
        return make_error_response(json(nullptr), -32700, "Parse error: NUL byte in frame");
    }

    // SEC-4 #4: pre-DOM nesting depth scan (string-aware).
    if (!json_nesting_within(raw_frame, kMaxFrameDepth)) {
        return make_error_response(json(nullptr), -32700, "Parse error: nesting depth exceeded");
    }

    json msg;
    try {
        msg = json::parse(raw_frame);
    } catch (const std::exception&) {
        return make_error_response(json(nullptr), -32700, "Parse error: invalid JSON");
    }

    // SEC-4 #6: post-parse DOM width cap (an 8 MiB frame of ~1M tiny objects
    // would otherwise balloon RSS). Checked before the batch rule so callers
    // get a precise "too many" error.
    if (msg.is_structured() && msg.size() > kMaxTopLevelChildren) {
        return make_error_response(id_of(msg), -32602,
                                   "Invalid params: too many top-level items");
    }

    // SEC-4 #5: batch rejection (top-level arrays / primitives).
    if (!msg.is_object()) {
        return make_error_response(json(nullptr), -32600, "Invalid Request: batches are not supported");
    }

    // No client-controlled field may terminate the process: any json type
    // error or other exception inside dispatch becomes a -32603 reply.
    try {
        return handle_message(msg);
    } catch (const json::exception& e) {
        return make_error_response(id_of(msg), -32603,
                                   std::string("Internal error: ") + e.what());
    } catch (const std::exception& e) {
        return make_error_response(id_of(msg), -32603,
                                   std::string("Internal error: ") + e.what());
    } catch (...) {
        return make_error_response(id_of(msg), -32603, "Internal error");
    }
}

std::optional<json> StdioServer::handle_message(const json& msg) {
    const auto method_it = msg.find("method");
    if (method_it == msg.end() || !method_it->is_string()) {
        return make_error_response(id_of(msg), -32600, "Invalid Request: missing method");
    }
    const std::string method = method_it->get<std::string>();

    // Notifications never get a response (blank lines are filtered earlier).
    if (method.rfind("notifications/", 0) == 0) return std::nullopt;

    const bool has_id = msg.find("id") != msg.end();
    if (!has_id) return std::nullopt;  // cannot respond without an id

    const json id = id_of(msg);
    const auto params_it = msg.find("params");
    const json params =
        (params_it != msg.end() && params_it->is_object()) ? *params_it : json::object();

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
                return make_error_response(
                    id, -32603, "Internal error: clientInfo.name/version must be strings");
            }
            if (name_it2 != ci->end()) ctx_.client_name = name_it2->get<std::string>();
            if (version_it != ci->end()) ctx_.client_version = version_it->get<std::string>();
        }

        json result = json::object();
        result["protocolVersion"] = protocol;  // ZC-3: echo client's version
        json capabilities = json::object();
        capabilities["resources"] = json::object();  // read-only list/read
        result["capabilities"] = std::move(capabilities);
        json server_info = json::object();
        server_info["name"] = "vibezoo";
        server_info["version"] = VIBEZOO_VERSION;
        result["serverInfo"] = server_info;
        result["instructions"] = kInstructions;
        return make_result_response(id, std::move(result));
    }

    if (method == "ping") {
        return make_result_response(id, json::object());
    }

    if (method == "tools/list") {
        json result = json::object();
        json tools = json::array();
        for (const ToolDefinition& def : kToolDefinitions) {
            tools.push_back(tool_definition_to_json(def));
        }
        result["tools"] = tools;
        return make_result_response(id, std::move(result));
    }

    if (method == "resources/list") {
        json res = json::object();
        res["uri"] = kSkillResourceUri;
        res["name"] = kSkillResourceName;
        res["description"] = kSkillResourceDescription;
        res["mimeType"] = "text/markdown";
        json result = json::object();
        result["resources"] = json::array({std::move(res)});
        return make_result_response(id, std::move(result));
    }

    if (method == "resources/read") {
        const auto uri_it = params.find("uri");
        if (uri_it == params.end() || !uri_it->is_string()) {
            return make_error_response(id, -32602, "Invalid params: missing uri");
        }
        const std::string uri = uri_it->get<std::string>();
        if (uri != kSkillResourceUri) {
            return make_error_response(id, -32602, "Invalid params: unknown resource uri");
        }
        json content = json::object();
        content["uri"] = kSkillResourceUri;
        content["mimeType"] = "text/markdown";
        content["text"] = std::string(kSearchToolDisciplineSkill);
        json result = json::object();
        result["contents"] = json::array({std::move(content)});
        return make_result_response(id, std::move(result));
    }

    if (method == "resources/templates/list") {
        json result = json::object();
        result["resourceTemplates"] = json::array();
        return make_result_response(id, std::move(result));
    }

    if (method == "prompts/list") {
        json result = json::object();
        result["prompts"] = json::array();
        return make_result_response(id, std::move(result));
    }

    if (method == "tools/call") {
        const auto name_it = params.find("name");
        if (name_it == params.end() || !name_it->is_string()) {
            return make_error_response(id, -32602, "Invalid params: missing tool name");
        }
        const std::string name = name_it->get<std::string>();
        if (!is_known_tool(name)) {
            return make_error_response(id, -32602, "Invalid params: unknown tool");
        }
        json args = json::object();
        const auto args_it = params.find("arguments");
        if (args_it != params.end()) {
            if (!args_it->is_object()) {
                return make_error_response(id, -32602, "Invalid params: arguments must be an object");
            }
            args = *args_it;
        }

        ToolResult tr = ToolRegistry::instance().dispatch(name, args, ctx_);

        // The response cap is enforced inside serialize_tool_result (ZC-8).
        json result;
        serialize_tool_result(tr, result);
        return make_result_response(id, std::move(result));
    }

    return make_error_response(id, -32601, "Method not found: " + method);
}

int StdioServer::run(std::istream& in, std::FILE* out) {
    FrameReader reader(in);
    while (true) {
        FrameReader::ReadOutcome outcome = reader.next();
        if (outcome.status == FrameReader::Status::Eof) return 0;  // ZC-1: fast teardown

        std::optional<json> response;
        if (outcome.status == FrameReader::Status::Oversized) {
            response = make_error_response(json(nullptr), -32700, "Parse error: frame exceeds 8 MiB");
        } else {
            response = handle_frame(outcome.payload);
        }
        if (!response) continue;  // blank line / notification: keep serving

        const std::string line =
            response->dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
        if (line.size() > 1) {
            std::fwrite(line.data(), 1, line.size(), out);
            std::fflush(out);
            if (std::ferror(out) != 0) return 0;  // broken stdout pipe (ZC-1)
        }
    }
}

}  // namespace vibezoo::mcp
