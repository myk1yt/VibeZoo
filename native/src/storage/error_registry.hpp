// VibeZoo native -- ~/.vibezoo-errors/registry.json error registry (blueprint
// §5 + §8.2 #7). Sibling .lock around RMW, newest-first array (max 100),
// epoch-ms int64 timestamps, home paths anonymized to "~".
#pragma once

#include <filesystem>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <utility>

#include "mcp/mcp_stdio.hpp"
#include "nlohmann/json.hpp"
#include "tools/tool_common.hpp"

namespace vibezoo::storage {

using mcp::ToolResult;
using nlohmann::ordered_json;

class ErrorRegistry {
public:
    static ErrorRegistry& instance();

    // Canonical registry path: ~/.vibezoo-errors/registry.json
    std::filesystem::path registry_path() const;

    // Records an entry (newest-first, capped at 100) under the sibling lock
    // and returns the new 8-hex entry id. Never throws.
    std::string record(const std::string& tool, const ordered_json& args,
                       std::string_view exception_type, std::string_view exception_message,
                       std::string_view file_line, std::string_view traceback = {});

    // Sets auto_fix_attempted=true and auto_fix_success=success on the entry
    // with the given id. Returns false when the id is unknown.
    bool mark_auto_fix(const std::string& entry_id, bool success);

    // Wraps a tool handler: zero overhead on success; on exception or on a
    // ToolResult with is_error=true records the failure atomically (ToolResult
    // errors under exception_type "ToolErrorResult") without altering the
    // result returned to the caller.
    template <typename Fn>
    auto guard(const std::string& tool, const ordered_json& args, Fn&& fn,
               const std::source_location loc = std::source_location::current())
        -> std::invoke_result_t<Fn>;
};

template <typename Fn>
auto ErrorRegistry::guard(const std::string& tool, const ordered_json& args, Fn&& fn,
                          const std::source_location loc) -> std::invoke_result_t<Fn> {
    static_assert(std::is_same_v<std::invoke_result_t<Fn>, ToolResult>,
                  "guard() requires a ToolResult-returning handler");
    const std::string file_line =
        std::string(loc.file_name()) + ":" + std::to_string(loc.line());
    try {
        ToolResult res = fn();
        if (res.is_error) {
            const std::string message = tools::truncate_utf8(res.text, 512);
            record(tool, args, "ToolErrorResult", message, file_line);
        }
        return res;
    } catch (const std::exception& e) {
        record(tool, args, typeid(e).name(), e.what(), file_line);
        ToolResult result;
        result.text = std::string("vibezoo tool '") + tool + "' failed: " + e.what();
        result.is_error = true;
        return result;
    } catch (...) {
        record(tool, args, "unknown", "non-std exception", file_line);
        ToolResult result;
        result.text = std::string("vibezoo tool '") + tool + "' failed with an unknown exception";
        result.is_error = true;
        return result;
    }
}

}  // namespace vibezoo::storage
