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
        R"({"type":"object","properties":{"action":{"type":"string","enum":["outline","references","call_graph","dependencies","impact"],"description":"Operation: outline lists symbols in a file; references finds symbol uses; call_graph maps callers/callees; dependencies lists imports; impact measures refactor blast radius."},"target_path":{"type":"string","default":"","description":"File or directory to analyze. Empty means the workspace root; dependencies and impact always span the workspace."},"symbol":{"type":"string","default":"","description":"Symbol name: required for references; optional filter for call_graph and impact (bare name, file::symbol, or Type::method)."},"depth":{"type":"integer","default":2,"minimum":1,"maximum":10,"description":"Call-graph recursion depth (1-10)."},"max_tokens":{"type":"integer","default":2000,"minimum":64,"maximum":100000,"description":"Output cap in tokens (64-100000); summary lines print before any truncation."},"include_external":{"type":"boolean","default":false,"description":"Include dependencies located outside the workspace."},"git_diff":{"type":"boolean","default":false,"description":"Limit impact analysis to files changed versus HEAD."}},"required":["action"],"additionalProperties":false})",
        "outline,references,call_graph,dependencies,impact",
    },
    {
        "vz_refactor",
        "Transactional multi-file fuzzy patcher and AST-aware identifier rename (skips "
        "comments/strings, preserves JS/TS shorthand keys, skips shadowed locals; always "
        "review dry_run diff before committing; use file_patterns to narrow scope) with "
        "backup and rollback.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["patch","rename_symbol"],"description":"patch applies SEARCH/REPLACE diff blocks; rename_symbol renames an identifier via AST syntax analysis (not a type checker)."},"path":{"type":"string","default":"","description":"Target file for a single patch. Use edits[] for multiple files."},"diff":{"type":"string","default":"","description":"SEARCH/REPLACE diff text for a single patch."},"edits":{"type":"array","description":"Multi-file patch list; applied in one transaction.","items":{"type":"object","properties":{"path":{"type":"string","description":"File to patch, relative to the workspace."},"diff":{"type":"string","description":"SEARCH/REPLACE diff text for this file."}},"required":["path","diff"],"additionalProperties":false}},"symbol":{"type":"string","default":"","description":"Symbol to rename (rename_symbol)."},"new_name":{"type":"string","default":"","description":"New name for rename_symbol."},"target_path":{"type":"string","default":"","description":"Directory the patch is confined to."},"file_patterns":{"type":"string","default":"","description":"Comma-separated globs limiting rename_symbol scope, e.g. src/**/*.ts."},"dry_run":{"type":"boolean","default":true,"description":"Preview the unified diff only; no files are written."}},"required":["action"],"additionalProperties":false})",
        "patch,rename_symbol",
    },
    {
        "vz_audit",
        "Sub-50ms static quality gate: cyclomatic complexity, entropy-based secret scanning, "
        "and diff-scoped audit.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["file","diff"],"description":"file audits a whole file; diff audits only changed lines."},"file_path":{"type":"string","default":"","description":"File to audit."},"base_ref":{"type":"string","default":"","description":"Git ref for a committed-range diff (diff base..HEAD). Leave empty to audit uncommitted changes (staged + unstaged vs HEAD)."},"severity":{"type":"string","enum":["all","high","medium"],"default":"all","description":"Minimum severity to report."},"run_linter":{"type":"boolean","default":false,"description":"Also run the configured linter."},"target_path":{"type":"string","default":"","description":"Directory subtree to audit, or the confine root for diff mode."}},"required":["action"],"additionalProperties":false})",
        "file,diff",
    },
    {
        "vz_whiteboard",
        "Bidirectional visual canvas bridge and native screen capture via VS Code IPC. "
        "read saves the canvas image to a file under the workspace-scoped whiteboard dir "
        "(<VIBEZOO_HOME>/workspaces/<key>/whiteboard/, or the legacy <VIBEZOO_HOME>/whiteboard/ "
        "without a workspace; latest.png, or latest.jpg for JPEG rasters) and returns the path "
        "plus an MCP image block; open the file with your vision tool to see it.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["draw","read","capture"],"description":"draw renders commands on the canvas; read returns the canvas snapshot; capture grabs screen/dropzone/file."},"commands":{"type":"string","default":"","description":"JSON array of drawing commands (draw only). Allowed types: rect, circle, line, arrow, text, polygon, freehand, image, clear. Example: [{\"type\":\"rect\",\"props\":{\"left\":10,\"top\":10,\"width\":120,\"height\":60,\"fill\":\"#fff\"}}]. Image objects must use data:image/ URIs."},"analyze":{"type":"boolean","default":false,"description":"Add OCR/SSA analysis to a screen capture (capture only; read is spatial layout)."},"source":{"type":"string","enum":["screen","dropzone","file"],"default":"screen","description":"capture source: screen, dropzone upload panel, or OS file picker."},"include_image":{"type":"boolean","default":true,"description":"Attach the raster image to the read response (set false for text only)."}},"required":["action"],"additionalProperties":false})",
        "draw,read,capture",
    },
    {
        "vz_inspect_file",
        "Multimodal file inspector: image SSA stats and OCR, DOCX, PDF, and multi-encoding "
        "text.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["list_uploads","analyze"],"description":"list_uploads lists the workspace dropzone history; analyze inspects a file."},"file_path":{"type":"string","default":"","description":"File to analyze."},"detail":{"type":"string","enum":["auto","low","high"],"default":"auto","description":"SSA detail level for images."},"ocr":{"type":"boolean","default":true,"description":"Run OCR on images (skipped when tesseract is missing)."},"ocr_lang":{"type":"string","default":"auto","description":"OCR language code; auto uses the configured default."},"include_image":{"type":"boolean","default":true,"description":"Attach the image as a vision content block."},"track_dropzone":{"type":"boolean","default":false,"description":"Record the file in the workspace dropzone upload session."}},"required":["action"],"additionalProperties":false})",
        "list_uploads,analyze",
    },
    {
        "vz_web",
        "SSRF-hardened web search and noise-stripped HTML-to-Markdown page fetch.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["search","fetch"],"description":"search queries a web engine; fetch downloads a page as Markdown."},"query":{"type":"string","default":"","description":"Search query (search only)."},"max_results":{"type":"integer","default":10,"minimum":1,"maximum":10,"description":"Result count cap (1-10). Mandatory 10 for engine exa/auto (billing); ddg is exempt."},"engine":{"type":"string","default":"auto","description":"Search engine: auto, exa, ddg, or a custom engine name from config.json."},"url":{"type":"string","default":"","description":"Page URL to fetch (fetch only)."},"max_length":{"type":"integer","default":50000,"description":"Fetch output cap in characters."}},"required":["action"],"additionalProperties":false})",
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
// Payload budget raised from the blueprint's 4.8 KiB: per-parameter descriptions
// (host UI renders them where GitHub-style MCP servers show help text) take
// precedence; the wire envelope itself is capped at 4 MiB (ZC-8).
static_assert(total_schema_bytes() < 16384, "total schema payload < 16 KiB minified");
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
