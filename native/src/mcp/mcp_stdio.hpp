// VibeZoo native -- MCP stdio wire engine (blueprint §3.2/§3.3).
// NDJSON framing, SEC-4 hardening, Zoo Code compatibility (ZC-1..ZC-8).
#pragma once

#include <cstddef>
#include <cstdio>
#include <istream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "nlohmann/json.hpp"

#include "version.hpp"

namespace vibezoo::mcp {

using json = nlohmann::ordered_json;

inline constexpr std::size_t kMaxInputFrameBytes = 8 * 1024 * 1024;  // 8 MiB (Crow SEC-4)
inline constexpr std::size_t kMaxResponseBytes   = 4 * 1024 * 1024;  // 4 MiB (< Zoo Code 10 MiB cap)
inline constexpr std::size_t kMaxFrameDepth      = 1000;             // Pre-DOM nesting cap
inline constexpr std::size_t kMaxTopLevelChildren = 200000;          // Post-parse DOM width cap
inline constexpr std::size_t kMaxTotalJsonNodes  = 200000;           // Post-parse DOM node-count cap
inline constexpr std::size_t kMaxToolNameLen     = 50;               // 64 - strlen("mcp--vibezoo--")

inline constexpr std::string_view kDefaultProtocolVersion = "2025-06-18";
inline constexpr std::string_view kSupportedProtocols[] = {
    "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05", "2024-10-07"};

struct RpcError : std::runtime_error {
    int code;  // -32700, -32600, -32601, -32602, -32603
    RpcError(int c, std::string msg) : std::runtime_error(std::move(msg)), code(c) {}
};

struct ToolError : std::runtime_error {
    explicit ToolError(std::string msg) : std::runtime_error(std::move(msg)) {}
};

struct ToolResult {
    std::string text;                         // Always emitted as content[0] = {type:"text", text:...}
    std::optional<std::string> image_base64;  // Optional content[1] = {type:"image", data:...}
    std::string image_mime = "image/jpeg";
    bool is_error = false;
};

// Per-session server state handed to tool handlers. Phase 2/3 extend it
// (AST cache, vision engine, ...); Phase 1 keeps it deliberately small.
struct ServerContext {
    bool debug = false;                 // VIBEZOO_DEBUG=1
    std::string client_name;            // initialize clientInfo.name (diagnostics only)
    std::string client_version;         // initialize clientInfo.version (diagnostics only)
    std::string protocol_version;       // negotiated protocol version
    std::string workspace_root;         // Zoo Code injects cwd = workspaceFolders[0]
};

// Interactive NDJSON frame pump over the stream buffer: frames end at the
// first LF (one trailing CR stripped), bytes are consumed in bulk whenever the
// stream already buffered them, and oversized lines are drained without OOM
// and reported as Oversized (the server answers -32700 and keeps serving).
class FrameReader {
public:
    enum class Status { Frame, Oversized, Eof };
    struct ReadOutcome {
        Status status;
        std::string payload;
    };

    explicit FrameReader(std::istream& in, std::size_t max_bytes = kMaxInputFrameBytes);
    ReadOutcome next();

private:
    std::istream& in_;
    std::size_t max_bytes_;
};

class StdioServer {
public:
    explicit StdioServer(ServerContext& ctx);  // Fail-open constructor
    // Pure, unit-testable: returns the exact NDJSON response line (no trailing
    // newline) for raw_frame, or nullopt when the frame produces no response
    // (blank/whitespace-only frames, notifications). The line is dumped exactly
    // once here -- callers write it to stdout as-is (no second dump in run()).
    std::optional<std::string> handle_frame(std::string_view raw_frame);
    std::optional<std::string> handle_message(const json& msg);
    int run(std::istream& in, std::FILE* out);  // 0 on stdin EOF or broken stdout pipe

private:
    ServerContext& ctx_;
};

// Serializes a tool result into the full JSON-RPC response envelope (single
// dump) while enforcing the ZC-8 4 MiB cap on the final payload: over the cap
// the image block is dropped first, then the text shrinks monotonically
// (FIX-021). Exposed for direct regression tests.
std::string serialize_tool_result(const json& id, const ToolResult& tr);

// String-aware pre-DOM nesting depth scan (runs BEFORE json::parse()).
bool json_nesting_within(std::string_view raw, std::size_t max_depth);

// Iterative (explicit-stack) DOM nesting depth check. dump() recurses, so a
// deeply nested in-memory value would overflow the stack before any exception
// could be thrown; this walks the tree without recursion first.
bool json_dom_depth_within(const json& value, std::size_t max_depth);

}  // namespace vibezoo::mcp
