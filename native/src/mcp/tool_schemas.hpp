// VibeZoo native -- frozen 6-tool registry (blueprint §5).
// One constexpr table drives MCP tools/list, future list-tools CLI output,
// install alwaysAllow, and compile-time validation (ZC-5/ZC-6).
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>

#include "mcp/mcp_stdio.hpp"

namespace vibezoo::mcp {

struct ToolDefinition {
    std::string_view name;
    std::string_view description;
    std::string_view input_schema;  // minified JSON Schema 2020-12 (clean object, no $ref)
    std::string_view actions;       // comma-separated action list (CLI/alwaysAllow source)
};

inline constexpr ToolDefinition kToolDefinitions[] = {
    {
        "vz_code_graph",
        "Tree-sitter structural intelligence: outline, references, call graph, dependencies, "
        "and refactor blast radius (impact).",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["outline","references","call_graph","dependencies","impact"]},"target_path":{"type":"string","default":""},"symbol":{"type":"string","default":""},"depth":{"type":"integer","default":2},"max_tokens":{"type":"integer","default":800},"include_external":{"type":"boolean","default":false},"git_diff":{"type":"boolean","default":false}},"required":["action"],"additionalProperties":false})",
        "outline,references,call_graph,dependencies,impact",
    },
    {
        "vz_refactor",
        "Transactional multi-file fuzzy patcher and AST-safe symbol renaming with backup "
        "and rollback.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["patch","rename_symbol"]},"path":{"type":"string","default":""},"diff":{"type":"string","default":""},"edits":{"type":"array","items":{"type":"object","properties":{"path":{"type":"string"},"diff":{"type":"string"}},"required":["path","diff"],"additionalProperties":false}},"symbol":{"type":"string","default":""},"new_name":{"type":"string","default":""},"target_path":{"type":"string","default":""},"file_patterns":{"type":"string","default":""},"dry_run":{"type":"boolean","default":true}},"required":["action"],"additionalProperties":false})",
        "patch,rename_symbol",
    },
    {
        "vz_audit",
        "Sub-50ms static quality gate: cyclomatic complexity, entropy-based secret scanning, "
        "and diff-scoped audit.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["file","diff"]},"file_path":{"type":"string","default":""},"base_ref":{"type":"string","default":""},"severity":{"type":"string","enum":["all","high","medium"],"default":"all"},"run_linter":{"type":"boolean","default":false},"target_path":{"type":"string","default":""}},"required":["action"],"additionalProperties":false})",
        "file,diff",
    },
    {
        "vz_whiteboard",
        "Bidirectional visual canvas bridge and native screen capture via VS Code IPC. "
        "read saves the canvas image to a file (~/.vibezoo/whiteboard/latest.png) and returns "
        "the path plus an MCP image block; open the file with your vision tool to see it.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["draw","read","capture"]},"commands":{"type":"string","default":""},"analyze":{"type":"boolean","default":false},"source":{"type":"string","enum":["screen","dropzone","file"],"default":"screen"},"include_image":{"type":"boolean","default":true}},"required":["action"],"additionalProperties":false})",
        "draw,read,capture",
    },
    {
        "vz_inspect_file",
        "Multimodal file inspector: image SSA stats and OCR, DOCX, PDF, and multi-encoding "
        "text.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["list_uploads","analyze"]},"file_path":{"type":"string","default":""},"detail":{"type":"string","enum":["auto","low","high"],"default":"auto"},"ocr":{"type":"boolean","default":true},"ocr_lang":{"type":"string","default":"auto"},"include_image":{"type":"boolean","default":true},"track_dropzone":{"type":"boolean","default":false}},"required":["action"],"additionalProperties":false})",
        "list_uploads,analyze",
    },
    {
        "vz_web",
        "SSRF-hardened web search and noise-stripped HTML-to-Markdown page fetch.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["search","fetch"]},"query":{"type":"string","default":""},"max_results":{"type":"integer","default":5},"engine":{"type":"string","default":"auto"},"url":{"type":"string","default":""},"max_length":{"type":"integer","default":50000}},"required":["action"],"additionalProperties":false})",
        "search,fetch",
    },
};

inline constexpr std::size_t kToolCount = std::size(kToolDefinitions);

// ZC-5: Zoo Code 64-char tool-name cap (mcp--vibezoo--<name>).
constexpr bool is_valid_tool_name(std::string_view n) {
    if (n.empty() || n.size() > kMaxToolNameLen) return false;
    for (const char c : n) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return n.find("--") == std::string_view::npos;
}

constexpr std::size_t total_schema_bytes() {
    std::size_t total = 0;
    for (const ToolDefinition& t : kToolDefinitions) total += t.input_schema.size();
    return total;
}

static_assert(kToolCount == 6, "exactly 6 vz_* tools (blueprint §1.2)");
static_assert(total_schema_bytes() < 4800, "total schema payload < 4.8 KiB minified (blueprint §5)");
static_assert(is_valid_tool_name(kToolDefinitions[0].name), "invalid tool name");
static_assert(is_valid_tool_name(kToolDefinitions[1].name), "invalid tool name");
static_assert(is_valid_tool_name(kToolDefinitions[2].name), "invalid tool name");
static_assert(is_valid_tool_name(kToolDefinitions[3].name), "invalid tool name");
static_assert(is_valid_tool_name(kToolDefinitions[4].name), "invalid tool name");
static_assert(is_valid_tool_name(kToolDefinitions[5].name), "invalid tool name");

// True when name is one of the frozen 6 (regardless of handler availability).
bool is_known_tool(std::string_view name);

// {name, description, inputSchema} wire shape for MCP tools/list.
json tool_definition_to_json(const ToolDefinition& def);

// ---------------------------------------------------------------------------
// Self-registering handler registry. Phase 2/3 tool TUs add:
//   static bool reg = ToolRegistry::instance().add("vz_code_graph", &handle);
// Handlers are wrapped in ErrorRegistry::guard inside dispatch().
// ---------------------------------------------------------------------------
using ToolHandler = std::function<ToolResult(const json& args, ServerContext& ctx)>;

class ToolRegistry {
public:
    static ToolRegistry& instance();

    bool add(std::string_view name, ToolHandler handler);
    bool contains(std::string_view name) const;

    // Unknown registered-name -> isError "tool not available in this build".
    // Known handler -> ErrorRegistry::guard(tool, args, handler).
    ToolResult dispatch(std::string_view name, const json& args, ServerContext& ctx) const;

private:
    std::map<std::string, ToolHandler, std::less<>> handlers_;
};

}  // namespace vibezoo::mcp
