// VibeZoo native -- structured JSONL debug logger for VIBEZOO_DEBUG=1 sessions
// (FIX-086). Appends one JSON object per line to
// <VIBEZOO_HOME>/logs/mcp.jsonl; rotates to mcp.jsonl.1 past 5 MiB.
// NEVER writes to stdout or stderr. Never records secrets, API keys, or
// patch/request bodies: only the fixed field set below.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace vibezoo::debug_log {

struct Entry {
    std::string method;         // JSON-RPC method (e.g. "tools/call")
    std::string tool;           // tools/call params.name
    std::string action;         // tools/call arguments.action
    std::int64_t duration_ms = 0;
    std::string workspace_key;  // 16-hex hash of the normalized workspace root
    bool is_error = false;
    std::string error_code;     // "rpc:<code>" | "tool_error" | "exception"; empty when ok
};

// Appends one entry as a JSON line (ts_ms, method, tool, action, duration_ms,
// workspace_key, is_error, error_code). Returns false on I/O failure; never
// throws and never writes to stdout/stderr.
bool emit(const Entry& entry);

// Appends a pre-rendered JSON object line (used by tests and emit()).
bool emit_fields(std::string_view json_object_line);

// <VIBEZOO_HOME>/logs/mcp.jsonl
std::filesystem::path log_path();

// 16-hex workspace key derived like storage::ipc::workspace_key (lowercase,
// backslashes, no trailing separator) so logs never carry raw paths.
std::string workspace_key(std::string_view workspace_root);

}  // namespace vibezoo::debug_log
