// VibeZoo native -- 6-tool registry implementation (dispatch wired to ErrorRegistry).
#include "mcp/tool_schemas.hpp"

#include <utility>

#include "storage/error_registry.hpp"

namespace vibezoo::mcp {

bool is_known_tool(std::string_view name) {
    for (const ToolDefinition& t : kToolDefinitions) {
        if (t.name == name) return true;
    }
    return false;
}

json tool_definition_to_json(const ToolDefinition& def) {
    json out = json::object();
    out["name"] = def.name;
    out["description"] = def.description;
    // Schema is stored as a minified string; parse into a real object for the
    // wire (ZC-6 normalization: type object, additionalProperties:false, no $ref).
    out["inputSchema"] = json::parse(def.input_schema);
    return out;
}

ToolRegistry& ToolRegistry::instance() {
    static ToolRegistry reg;
    return reg;
}

bool ToolRegistry::add(std::string_view name, ToolHandler handler) {
    if (!is_valid_tool_name(name) || !handler) return false;
    const std::string key(name);
    return handlers_.emplace(key, std::move(handler)).second;
}

bool ToolRegistry::contains(std::string_view name) const {
    return handlers_.find(name) != handlers_.end();
}

ToolResult ToolRegistry::dispatch(std::string_view name, const json& args,
                                  ServerContext& ctx) const {
    const auto it = handlers_.find(name);
    if (it == handlers_.end()) {
        ToolResult missing;
        missing.text = "tool not available in this build";
        missing.is_error = true;
        return missing;
    }
    auto& registry = storage::ErrorRegistry::instance();
    return registry.guard(std::string(name), args, [&] { return it->second(args, ctx); });
}

}  // namespace vibezoo::mcp
