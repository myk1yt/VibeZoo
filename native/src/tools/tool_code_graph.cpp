#include "tools/tool_code_graph.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "ast/ast_engine.hpp"
#include "ast/workspace_walker.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "settings.hpp"
#include "tools/tool_common.hpp"

namespace vibezoo::tools {
namespace {

using mcp::ToolError;
namespace fs = std::filesystem;
using ast::AstEngine;
using PathSet = std::set<fs::path, std::less<>>;

struct Graph {
    fs::path root;
    PathSet files;
    std::unordered_map<std::string, std::vector<ast::FunctionInfo>> definitions;
    std::unordered_map<std::string, std::vector<std::string>> callers;
    std::unordered_map<std::string, std::vector<std::string>> callees;
    std::map<std::string, std::vector<std::string>> imports;
};

std::string arg_string(const mcp::json& args, const char* key, std::string fallback = {}) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) return fallback;
    if (!it->is_string()) throw ToolError(std::string(key) + " must be a string");
    return it->get<std::string>();
}

int arg_int(const mcp::json& args, const char* key, int fallback, int minimum, int maximum) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) return fallback;
    if (!it->is_number_integer()) throw ToolError(std::string(key) + " must be an integer");
    const int value = it->get<int>();
    if (value < minimum || value > maximum) {
        throw ToolError(std::string(key) + " must be between " + std::to_string(minimum) + " and " +
                        std::to_string(maximum));
    }
    return value;
}

bool arg_bool(const mcp::json& args, const char* key, bool fallback = false) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) return fallback;
    if (!it->is_boolean()) throw ToolError(std::string(key) + " must be a boolean");
    return it->get<bool>();
}

std::vector<fs::path> target_files(const fs::path& root, const std::string& target,
                                   const ast::WalkOptions& options) {
    if (!target.empty()) {
        const fs::path path = confine_to_directory(root, platform::path_from_utf8(target));
        std::error_code ec;
        if (fs::is_regular_file(platform::path_for_io(path), ec)) {
            if (ast::is_supported_source(path)) {
                const auto size = fs::file_size(path, ec);
                if (!ec && size > options.max_file_bytes) {
                    if (options.skipped_oversized != nullptr) ++*options.skipped_oversized;
                    return {};
                }
                return {path};
            }
            return {};
        }
        if (fs::is_directory(platform::path_for_io(path), ec)) {
            // Subtree walk: never the whole workspace for a directory target.
            return ast::walk_workspace(root, "", true, path, &options);
        }
        throw ToolError("file not found: " + platform::path_to_utf8(path));
    }
    return ast::walk_workspace(root, "", true, {}, &options);
}

std::string file_key(const fs::path& root, const fs::path& path) {
    return ast::relative_display(root, path);
}

std::string node_key(const fs::path& root, const fs::path& path, const std::string& name) {
    return file_key(root, path) + "::" + name;
}

fs::path resolve_import(const fs::path& root, const fs::path& from, std::string spec);

void collect_graph(Graph& graph, const std::vector<fs::path>& files) {
    auto& engine = AstEngine::instance();
    for (const auto& path : files) {
        graph.files.insert(path);
        for (const auto& fn : engine.functions(path)) {
            if (fn.kind == "function" || fn.kind == "method") {
                graph.definitions[node_key(graph.root, path, fn.name)].push_back(fn);
            }
        }
        graph.imports[file_key(graph.root, path)] = engine.import_specifiers(path);
    }
    std::map<std::string, std::vector<std::string>> by_name;
    for (const auto& [key, unused] : graph.definitions) {
        (void)unused;
        by_name[key.substr(key.rfind("::") + 2)].push_back(key);
    }
    for (const auto& path : files) {
        const std::string file = file_key(graph.root, path);
        for (const auto& call : engine.call_sites(path)) {
            if (call.caller.empty() || call.callee.empty()) continue;
            const std::string caller_key = node_key(graph.root, path, call.caller);
            std::string callee_key;
            if (graph.definitions.contains(node_key(graph.root, path, call.callee))) {
                callee_key = node_key(graph.root, path, call.callee);
            } else {
                const auto imports = graph.imports.find(file);
                if (imports != graph.imports.end()) {
                    for (const auto& spec : imports->second) {
                        const fs::path resolved = resolve_import(graph.root, path, spec);
                        if (!resolved.empty() &&
                            graph.definitions.contains(node_key(graph.root, resolved, call.callee))) {
                            callee_key = node_key(graph.root, resolved, call.callee);
                            break;
                        }
                    }
                }
                if (callee_key.empty()) {
                    const auto found = by_name.find(call.callee);
                    if (found != by_name.end() && found->second.size() == 1) {
                        callee_key = found->second.front();
                    } else {
                        callee_key = "@" + call.callee;
                    }
                }
            }
            auto& outgoing = graph.callees[caller_key];
            if (std::find(outgoing.begin(), outgoing.end(), callee_key) == outgoing.end()) {
                outgoing.push_back(callee_key);
            }
            auto& incoming = graph.callers[callee_key];
            if (std::find(incoming.begin(), incoming.end(), caller_key) == incoming.end()) {
                incoming.push_back(caller_key);
            }
        }
    }
}

fs::path resolve_import(const fs::path& root, const fs::path& from, std::string spec) {
    namespace fs = std::filesystem;
    if (spec.empty() || spec.starts_with('@') || spec.starts_with("node:")) return {};
    if (spec.starts_with(".") || spec.starts_with('/') || spec.starts_with('<')) {
        while (!spec.empty() && (spec.front() == '<' || spec.front() == '"' || spec.front() == '\'')) {
            spec.erase(spec.begin());
        }
        while (!spec.empty() && (spec.back() == '>' || spec.back() == '"' || spec.back() == '\'')) {
            spec.pop_back();
        }
        fs::path base = spec.starts_with('/') ? root / platform::path_from_utf8(spec.substr(1))
                                             : from.parent_path() / platform::path_from_utf8(spec);
        if (base.extension().empty()) {
            for (const char* ext : {".ts", ".tsx", ".js", ".jsx", ".mjs", ".cjs", ".py", ".go",
                                    ".rs", ".cpp", ".hpp", ".h", ".cc", ".cxx"}) {
                const fs::path candidate =
                    platform::path_from_utf8(platform::path_to_utf8(base) + ext);
                if (fs::is_regular_file(candidate)) return fs::weakly_canonical(candidate);
            }
            if (fs::is_regular_file(base)) return fs::weakly_canonical(base);
            for (const char* ext : {".ts", ".tsx", ".js", ".py"}) {
                const fs::path candidate = base / platform::path_from_utf8(std::string("index") + ext);
                if (fs::is_regular_file(candidate)) {
                    return fs::weakly_canonical(candidate);
                }
            }
        }
        return fs::is_regular_file(base) ? fs::weakly_canonical(base) : fs::path{};
    }
    if (from.extension() == ".py") {
        std::replace(spec.begin(), spec.end(), '.', '/');
        fs::path base = root / platform::path_from_utf8(spec);
        for (const char* ext : {".py", "/__init__.py"}) {
            const fs::path candidate =
                platform::path_from_utf8(platform::path_to_utf8(base) + ext);
            if (fs::is_regular_file(candidate)) return fs::weakly_canonical(candidate);
        }
    }
    return {};
}

std::vector<std::vector<std::string>> strongly_connected(const Graph& graph) {
    std::map<std::string, int> index;
    std::map<std::string, int> low;
    std::set<std::string> on_stack;
    std::vector<std::string> stack;
    std::vector<std::vector<std::string>> result;
    int next = 0;
    std::function<void(const std::string&)> visit = [&](const std::string& v) {
        index[v] = low[v] = next++;
        stack.push_back(v);
        on_stack.insert(v);
        auto it = graph.imports.find(v);
        if (it != graph.imports.end()) {
            const fs::path from = graph.root / platform::path_from_utf8(v);
            for (const auto& spec : it->second) {
                const auto resolved = resolve_import(graph.root, from, spec);
                if (resolved.empty()) continue;
                const std::string w = ast::relative_display(graph.root, resolved);
                if (!index.contains(w)) {
                    visit(w);
                    low[v] = std::min(low[v], low[w]);
                } else if (on_stack.contains(w)) {
                    low[v] = std::min(low[v], index[w]);
                }
            }
        }
        if (low[v] == index[v]) {
            std::vector<std::string> component;
            while (true) {
                const std::string w = stack.back();
                stack.pop_back();
                on_stack.erase(w);
                component.push_back(w);
                if (w == v) break;
            }
            if (component.size() > 1) result.push_back(std::move(component));
        }
    };
    for (const auto& [file, unused] : graph.imports) {
        (void)unused;
        if (!index.contains(file)) visit(file);
    }
    return result;
}

std::string outline_text(const fs::path& root, const std::vector<fs::path>& files,
                         std::size_t skipped_oversized, std::uint64_t max_file_bytes) {
    std::string out = "## Outline\n";
    for (const auto& path : files) {
        const auto entries = AstEngine::instance().outline(path);
        if (entries.empty()) continue;
        out += "\n### " + ast::relative_display(root, path) + "\n";
        for (const auto& entry : entries) {
            out += "- " + std::string(entry.exported ? "exported " : "") + entry.kind + " `" +
                   entry.name + "` L" + std::to_string(entry.start_line) + "-" +
                   std::to_string(entry.end_line) + ": `" + entry.signature + "`\n";
        }
    }
    if (skipped_oversized > 0) {
        out += "\n- Skipped " + std::to_string(skipped_oversized) +
               " oversized files (>" + std::to_string(max_file_bytes) + " bytes)\n";
    }
    return out;
}

std::string references_text(const fs::path& root, const std::vector<fs::path>& files,
                            const std::string& symbol) {
    std::string out = "## References: `" + symbol + "`\n";
    std::size_t definitions = 0;
    std::size_t usages = 0;
    for (const auto& path : files) {
        const auto hits = AstEngine::instance().find_identifier_nodes(path, symbol);
        if (hits.empty()) continue;
        out += "\n### " + ast::relative_display(root, path) + "\n";
        for (const auto& hit : hits) {
            if (hit.kind == "definition") ++definitions;
            else ++usages;
            out += "- " + hit.kind + " L" + std::to_string(hit.line) +
                   (hit.scope.empty() ? "" : " in `" + hit.scope + "`") + "\n";
        }
    }
    out += "\nDefinitions: " + std::to_string(definitions) + ", usages: " + std::to_string(usages) + "\n";
    return out;
}

std::string display_node(const Graph& graph, const std::string& key) {
    if (key.starts_with('@')) return key.substr(1);
    const auto sep = key.rfind("::");
    if (sep == std::string::npos) return key;
    const std::string name = key.substr(sep + 2);
    std::size_t count = 0;
    for (const auto& [candidate, unused] : graph.definitions) {
        (void)unused;
        if (candidate.substr(candidate.rfind("::") + 2) == name) ++count;
    }
    return count > 1 ? key : name;
}

std::string call_graph_text(const Graph& graph, int depth,
                            const std::string& symbol) {
    std::string out = "## Call graph (depth " + std::to_string(depth) + ")\n";
    std::set<std::string> roots;
    if (!symbol.empty()) {
        for (const auto& [key, definitions] : graph.definitions) {
            (void)definitions;
            if (key.ends_with("::" + symbol)) roots.insert(key);
        }
        if (roots.empty()) roots.insert("@" + symbol);
    } else {
        for (const auto& [key, definitions] : graph.definitions) {
            (void)definitions;
            roots.insert(key);
        }
    }
    std::set<std::pair<std::string, std::string>> emitted;
    std::deque<std::pair<std::string, int>> pending;
    for (const auto& root_name : roots) pending.emplace_back(root_name, 0);
    while (!pending.empty()) {
        auto [name, level] = pending.front();
        pending.pop_front();
        if (level >= depth) continue;
        const auto it = graph.callees.find(name);
        if (it == graph.callees.end()) continue;
        for (const auto& callee : it->second) {
            if (!emitted.emplace(name, callee).second) continue;
            out += "- `" + display_node(graph, name) + "` -> `" + display_node(graph, callee) + "`\n";
            pending.emplace_back(callee, level + 1);
        }
    }
    std::string dead;
    for (const auto& [name, definitions] : graph.definitions) {
        (void)definitions;
        if (name.starts_with('<') || name.ends_with("::<")) continue;
        if (!graph.callers.contains(name)) dead += "- `" + display_node(graph, name) + "`\n";
    }
    if (!dead.empty()) out += "\n### Unreferenced functions\n" + dead;
    out += "\nFiles scanned: " + std::to_string(graph.files.size()) + "\n";
    return out;
}

std::string dependencies_text(const fs::path& root, const Graph& graph, bool include_external) {
    std::string out = "## Dependencies\n";
    std::map<std::string, std::vector<std::string>> adjacency;
    for (const auto& file : graph.files) {
        const auto found = graph.imports.find(platform::path_to_utf8(file));
        if (found == graph.imports.end()) continue;
        for (const auto& spec : found->second) {
            auto resolved = resolve_import(root, file, spec);
            if (!resolved.empty() && !graph.files.contains(resolved)) resolved.clear();
            std::string dep = resolved.empty() ? spec : ast::relative_display(root, resolved);
            if (resolved.empty() && !include_external) continue;
            adjacency[ast::relative_display(root, file)].push_back(dep);
        }
    }
    for (const auto& [file, deps] : adjacency) {
        out += "- `" + file + "` ->";
        for (const auto& dep : deps) out += " `" + dep + "`";
        if (deps.empty()) out += " (none)";
        out += "\n";
    }
    auto cycles = strongly_connected(graph);
    if (cycles.empty()) {
        out += "\nCycles: none\n";
    } else {
        out += "\n### Cycles\n";
        for (const auto& cycle : cycles) {
            out += "- ";
            for (const auto& file : cycle) out += file + " -> ";
            out += cycle.front() + "\n";
        }
    }
    return out;
}

std::vector<fs::path> changed_files(const fs::path& root) {
    const std::wstring git = platform::resolve_executable(L"git");
    std::vector<fs::path> files;
    if (git.empty()) return files;  // git unavailable: no changed-file list
    std::string root_error;
    const fs::path repo_root = git_repo_root(root, root_error);
    if (repo_root.empty()) return files;
    platform::ProcessSpec spec;
    spec.command = git;
    spec.args = {L"diff", L"--name-only", L"-z", L"--diff-filter=ACMR", L"HEAD"};
    spec.cwd = repo_root.wstring();
    platform::ProcessResult result;
    try {
        result = platform::ProcessRunner::run(spec);
    } catch (const std::exception&) {
        return files;
    }
    std::size_t start = 0;
    while (start < result.stdout_text.size()) {
        const std::size_t end = result.stdout_text.find('\0', start);
        if (end == std::string::npos) break;
        const std::string line = result.stdout_text.substr(start, end - start);
        start = end + 1;
        if (line.empty()) continue;
        // -z emits raw UTF-8 paths without C quoting.
        std::error_code cec;
        const fs::path full = repo_root / platform::path_from_utf8(line);
        if (!fs::exists(full, cec)) continue;
        const fs::path canon = platform::canonical_or_lexical(full);
        // A subdirectory target_path audits only that subtree.
        if (!path_is_within(root, canon)) continue;
        if (ast::is_supported_source(canon)) files.push_back(canon);
    }
    return files;
}

std::string impact_text(const fs::path& root, const Graph& graph, const std::string& symbol,
                        bool git_diff, const std::string& target) {
    std::string out = "## Impact\n";
    std::set<std::string> changed;
    if (git_diff) {
        for (const auto& file : changed_files(root)) {
            changed.insert(ast::relative_display(root, file));
            out += "- Changed file: `" + ast::relative_display(root, file) + "`\n";
        }
        if (changed.empty()) out += "- No changed files (git unavailable or no changes).\n";
    } else if (!target.empty()) {
        changed.insert(ast::relative_display(
            root, confine_to_directory(root, platform::path_from_utf8(target))));
    }
    if (!symbol.empty()) {
        std::set<std::string> seen;
        std::deque<std::pair<std::string, int>> pending;
        for (const auto& [key, definitions] : graph.definitions) {
            (void)definitions;
            if (key.ends_with("::" + symbol)) {
                if (seen.insert(key).second) pending.emplace_back(key, 0);
            }
        }
        if (pending.empty()) pending.emplace_back("@" + symbol, 0);
        while (!pending.empty()) {
            auto [name, depth] = pending.front();
            pending.pop_front();
            const auto it = graph.callers.find(name);
            if (it == graph.callers.end()) continue;
            for (const auto& caller : it->second) {
                out += "- Caller (hop " + std::to_string(depth + 1) + "): `" +
                       display_node(graph, caller) + "` -> `" + display_node(graph, name) + "`\n";
                if (depth < 1 && seen.insert(caller).second) pending.emplace_back(caller, depth + 1);
            }
        }
    }
    std::map<std::string, std::vector<std::string>> reverse;
    for (const auto& file : graph.files) {
        const auto found = graph.imports.find(platform::path_to_utf8(file));
        if (found == graph.imports.end()) continue;
        for (const auto& spec : found->second) {
            const auto resolved = resolve_import(root, file, spec);
            if (resolved.empty()) continue;
            reverse[platform::path_to_utf8(resolved)].push_back(ast::relative_display(root, file));
        }
    }
    std::set<std::string> visited;
    std::deque<fs::path> pending;
    for (const auto& file : graph.files) {
        if (changed.contains(ast::relative_display(root, file))) pending.push_back(file);
    }
    while (!pending.empty()) {
        auto current = pending.front();
        pending.pop_front();
        const auto key = platform::path_to_utf8(current);
        if (!visited.insert(key).second) continue;
        const auto found = reverse.find(key);
        if (found == reverse.end()) continue;
        for (const auto& importer : found->second) {
            out += "- Reverse importer: `" + importer + "` -> `" + ast::relative_display(root, current) +
                   "`\n";
            // `importer` is a relative_display string (root-relative); resolve
            // it against root and confine there.
            pending.push_back(confine_to_directory(
                root, root / platform::path_from_utf8(importer)));
        }
    }
    if (out.find('\n') == out.size() - 1) out += "- No impact data available.\n";
    return out;
}

mcp::ToolResult run(const mcp::json& args, mcp::ServerContext& ctx) {
    const std::string action = arg_string(args, "action");
    if (action != "outline" && action != "references" && action != "call_graph" &&
        action != "dependencies" && action != "impact") {
        throw ToolError("invalid action '" + action + "' (expected outline, references, call_graph, dependencies, impact)");
    }
    const std::string target = arg_string(args, "target_path");
    const auto root = resolve_workspace_root(target.empty() ? std::nullopt
                                                             : std::optional<std::string>(target));
    const auto& configured = settings::instance().code_graph;
    bool target_is_file = false;
    if (!target.empty()) {
        const fs::path confined = confine_to_directory(root, platform::path_from_utf8(target));
        std::error_code ec;
        target_is_file = fs::is_regular_file(platform::path_for_io(confined), ec);
    }
    std::size_t skipped_oversized = 0;
    ast::WalkOptions walk_options;
    walk_options.exclude = configured.exclude;
    walk_options.max_file_bytes = configured.max_file_bytes;
    walk_options.skipped_oversized = &skipped_oversized;
    auto files = target_files(root, target, walk_options);
    if (action == "dependencies" || action == "impact" ||
        (action == "call_graph" && !target_is_file)) {
        files = ast::walk_workspace(root, "", true, {}, &walk_options);
    }
    std::string text;
    if (action == "outline") {
        text = outline_text(root, files, skipped_oversized, walk_options.max_file_bytes);
    } else if (action == "references") {
        const std::string symbol = arg_string(args, "symbol");
        if (symbol.empty()) throw ToolError("references requires symbol");
        text = references_text(root, files, symbol);
    } else {
        Graph graph;
        graph.root = root;
        collect_graph(graph, files);
        if (action == "call_graph") {
            text = call_graph_text(graph, arg_int(args, "depth", 2, 1, 10),
                                   arg_string(args, "symbol"));
        } else if (action == "dependencies") {
            text = dependencies_text(root, graph, arg_bool(args, "include_external"));
        } else {
            text = impact_text(root, graph, arg_string(args, "symbol"),
                               arg_bool(args, "git_diff"), target);
        }
    }
    text = truncate_to_tokens(text, static_cast<std::size_t>(arg_int(args, "max_tokens", 800, 64, 100000)));
    (void)ctx;
    return {std::move(text), std::nullopt, "image/jpeg", false};
}

}  // namespace

mcp::ToolResult handle_code_graph(const mcp::json& args, mcp::ServerContext& ctx) {
    return run(args, ctx);
}

static const bool _reg_code_graph = mcp::ToolRegistry::instance().add("vz_code_graph", &handle_code_graph);

}  // namespace vibezoo::tools
