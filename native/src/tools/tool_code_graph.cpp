#include "tools/tool_code_graph.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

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

// Caller name for calls at module top level (outside any named scope).
constexpr const char* kModuleScope = "<module>";

// Every Graph map is keyed by file_key(): a root-relative, forward-slash
// normalized path (FIX-007 step 3 unifies the key convention).
struct Graph {
    fs::path root;
    PathSet files;
    std::unordered_map<std::string, std::vector<ast::FunctionInfo>> definitions;
    std::unordered_map<std::string, std::vector<std::string>> callers;
    std::unordered_map<std::string, std::vector<std::string>> callees;
    // file_key -> import specifiers, plus the parallel memoized resolution:
    // file_key of the in-workspace target, "" for external/unresolved. One
    // resolve_import pass per file (FIX-034 syscall storm).
    std::map<std::string, std::vector<std::string>> imports;
    std::map<std::string, std::vector<std::string>> resolved_imports;
    // bare definition name -> number of distinct definition keys; makes
    // display_node O(1) (FIX-034).
    std::unordered_map<std::string, std::size_t> name_counts;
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

std::vector<fs::path> target_files(const fs::path& root, const fs::path& target,
                                   const ast::WalkOptions& options) {
    if (!target.empty()) {
        const fs::path path = confine_to_directory(root, target);
        std::error_code ec;
        if (fs::is_regular_file(platform::path_for_io(path), ec)) {
            if (ast::is_supported_source(path)) {
                const auto size = fs::file_size(platform::path_for_io(path), ec);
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

// Root-relative forward-slash key: the single key convention for every Graph
// map (imports, resolved_imports, definitions, callers, callees, changed).
std::string file_key(const fs::path& root, const fs::path& path) {
    std::string key = ast::relative_display(root, path);
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

std::string bare_name(const std::string& key) {
    const auto sep = key.rfind("::");
    return sep == std::string::npos ? key : key.substr(sep + 2);
}

fs::path resolve_import(const fs::path& root, const fs::path& from, std::string spec);

// One resolved function symbol inside a file: `qualified` is the raw name for
// top-level functions and `Type::method` for methods (FIX-034 node_key with
// enclosing type).
struct DefSym {
    std::string qualified;
    std::string raw;
    std::string kind;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
};

// collect_outline already qualifies container children as `Type::name`; match
// those entries against functions() results to key methods as
// `file::Type::method` so A::run and B::run never merge.
std::string qualify_definition(const std::vector<ast::OutlineEntry>& outline,
                               const ast::FunctionInfo& fn) {
    for (const auto& entry : outline) {
        if (entry.kind != fn.kind || entry.start_line != fn.start_line) continue;
        const auto sep = entry.name.rfind("::");
        if (sep != std::string::npos) {
            if (entry.name.compare(sep + 2, std::string::npos, fn.name) == 0) return entry.name;
        } else if (entry.name == fn.name) {
            return fn.name;
        }
    }
    return fn.name;
}

// "A::method" -> "A"; top-level "method" -> "".
std::string type_qualifier(const std::string& qualified_in_file) {
    const auto sep = qualified_in_file.rfind("::");
    if (sep == std::string::npos) return {};
    return qualified_in_file.substr(0, sep);
}

// Resolves a caller scope name to its definition key suffix. Prefers the
// definition whose line range contains the call (disambiguates A::run vs
// B::run), then a unique raw-name match.
std::string resolve_caller(const std::vector<DefSym>& defs, const std::string& raw,
                           std::size_t line) {
    if (raw == kModuleScope) return raw;
    const DefSym* contained = nullptr;
    std::size_t contained_count = 0;
    const DefSym* unique = nullptr;
    std::size_t raw_count = 0;
    for (const auto& def : defs) {
        if (def.raw != raw) continue;
        ++raw_count;
        unique = &def;
        if (line >= def.start_line && line <= def.end_line) {
            ++contained_count;
            contained = &def;
        }
    }
    if (contained_count == 1) return contained->qualified;
    if (raw_count == 1) return unique->qualified;
    return raw;
}

// True when the callee at `line` is a receiver call (obj.get(), a->get(),
// A::get): some call node starting on that line contains the callee preceded
// by a member/qualified operator. Receiver calls never use the
// workspace-unique free-function guess (FIX-034).
bool is_member_call(const std::string* text, const std::vector<ast::AstNodeRange>& calls,
                    std::size_t line, const std::string& callee) {
    if (text == nullptr || callee.empty()) return false;
    for (const auto& range : calls) {
        if (range.start_line != line) continue;
        if (range.start_byte > range.end_byte || range.end_byte > text->size()) continue;
        const std::string_view slice(text->data() + range.start_byte,
                                     range.end_byte - range.start_byte);
        std::size_t pos = 0;
        while ((pos = slice.find(callee, pos)) != std::string_view::npos) {
            std::size_t begin = pos;
            while (begin > 0 && (slice[begin - 1] == ' ' || slice[begin - 1] == '\t' ||
                                 slice[begin - 1] == '\n' || slice[begin - 1] == '\r')) {
                --begin;
            }
            bool member = begin >= 1 && slice[begin - 1] == '.';
            if (!member && begin >= 2) {
                const std::string_view prev = slice.substr(begin - 2, 2);
                member = prev == "->" || prev == "::" || prev == "?.";
            }
            if (member) return true;
            pos += callee.size();
        }
    }
    return false;
}

void collect_graph(Graph& graph, const std::vector<fs::path>& files) {
    auto& engine = AstEngine::instance();
    std::unordered_map<std::string, std::vector<DefSym>> defs_by_file;
    for (const auto& path : files) {
        graph.files.insert(path);
        const std::string fk = file_key(graph.root, path);
        const auto outline = engine.outline(path);
        auto& syms = defs_by_file[fk];
        for (const auto& fn : engine.functions(path)) {
            if (fn.kind != "function" && fn.kind != "method") continue;
            const std::string qualified = qualify_definition(outline, fn);
            syms.push_back({qualified, fn.name, fn.kind, fn.start_line, fn.end_line});
            graph.definitions[fk + "::" + qualified].push_back(fn);
        }
        graph.imports[fk] = engine.import_specifiers(path);
    }
    for (const auto& [key, unused] : graph.definitions) {
        (void)unused;
        ++graph.name_counts[bare_name(key)];
    }
    // Memoized import resolution: exactly one resolve_import pass per file
    // (FIX-034), computed once and shared by dependencies/impact/cycles/calls.
    for (const auto& path : files) {
        const std::string fk = file_key(graph.root, path);
        const auto specs_it = graph.imports.find(fk);
        if (specs_it == graph.imports.end()) continue;
        auto& resolved = graph.resolved_imports[fk];
        resolved.resize(specs_it->second.size());
        for (std::size_t i = 0; i < specs_it->second.size(); ++i) {
            const fs::path target = resolve_import(graph.root, path, specs_it->second[i]);
            if (!target.empty() && graph.files.contains(target)) {
                resolved[i] = file_key(graph.root, target);
            }
        }
    }
    std::map<std::string, std::vector<std::string>> by_name;
    for (const auto& [key, unused] : graph.definitions) {
        (void)unused;
        by_name[bare_name(key)].push_back(key);
    }
    static const std::vector<DefSym> kNoDefs;
    for (const auto& path : files) {
        const std::string fk = file_key(graph.root, path);
        const auto calls = engine.call_sites(path);
        if (calls.empty()) continue;
        const auto call_ranges = engine.node_ranges(path, {"call_expression", "call"});
        const auto snap = engine.snapshot(path);
        const std::string* text = snap ? snap.text : nullptr;
        const auto defs_it = defs_by_file.find(fk);
        const std::vector<DefSym>& defs = defs_it != defs_by_file.end() ? defs_it->second : kNoDefs;
        for (const auto& call : calls) {
            if (call.callee.empty()) continue;
            const std::string caller_raw = call.caller.empty() ? kModuleScope : call.caller;
            const std::string caller_qualified = resolve_caller(defs, caller_raw, call.line);
            const std::string caller_key = fk + "::" + caller_qualified;
            const std::string caller_type = type_qualifier(caller_qualified);
            const bool member = is_member_call(text, call_ranges, call.line, call.callee);

            std::string callee_key;
            // 1) same-file definition; multiple raw matches (A::run / B::run)
            //    are disambiguated by the caller's enclosing type.
            {
                const DefSym* match = nullptr;
                std::size_t count = 0;
                const DefSym* typed = nullptr;
                std::size_t typed_count = 0;
                for (const auto& def : defs) {
                    if (def.raw != call.callee) continue;
                    ++count;
                    match = &def;
                    if (!caller_type.empty() && type_qualifier(def.qualified) == caller_type) {
                        ++typed_count;
                        typed = &def;
                    }
                }
                if (count == 1 && match != nullptr) {
                    callee_key = fk + "::" + match->qualified;
                } else if (typed_count == 1 && typed != nullptr) {
                    callee_key = fk + "::" + typed->qualified;
                }
            }
            // 2) explicit import binding: unique raw match across imported
            //    files; ambiguity never guesses.
            if (callee_key.empty()) {
                const auto res_it = graph.resolved_imports.find(fk);
                if (res_it != graph.resolved_imports.end()) {
                    std::string bound;
                    bool ambiguous = false;
                    for (const std::string& target : res_it->second) {
                        if (target.empty()) continue;
                        const auto tdefs_it = defs_by_file.find(target);
                        if (tdefs_it == defs_by_file.end()) continue;
                        const DefSym* match = nullptr;
                        std::size_t count = 0;
                        for (const auto& def : tdefs_it->second) {
                            if (def.raw != call.callee) continue;
                            ++count;
                            match = &def;
                        }
                        if (count == 0) continue;
                        if (count > 1 || !bound.empty()) {
                            ambiguous = true;
                            break;
                        }
                        bound = target + "::" + match->qualified;
                    }
                    if (!ambiguous) callee_key = bound;
                }
            }
            // 3) workspace-unique fallback for BARE calls only: a receiver
            //    call (obj.get()) must never bind to a free function get().
            if (callee_key.empty() && !member) {
                const auto found = by_name.find(call.callee);
                if (found != by_name.end() && found->second.size() == 1) {
                    callee_key = found->second.front();
                }
            }
            if (callee_key.empty()) callee_key = "@" + call.callee;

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
    if (spec.starts_with('.') || spec.starts_with('/') || spec.starts_with('<')) {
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

// Existence-independent candidates of an import spec, mirroring
// resolve_import's candidate order. Used to attribute broken importers of
// deleted/renamed-away files (FIX-077).
std::vector<fs::path> import_candidates(const fs::path& root, const fs::path& from,
                                        std::string spec) {
    std::vector<fs::path> out;
    if (spec.empty() || spec.starts_with('@') || spec.starts_with("node:")) return out;
    if (spec.starts_with('.') || spec.starts_with('/') || spec.starts_with('<')) {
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
                out.push_back(platform::path_from_utf8(platform::path_to_utf8(base) + ext));
            }
            out.push_back(base);
            for (const char* ext : {".ts", ".tsx", ".js", ".py"}) {
                out.push_back(base / platform::path_from_utf8(std::string("index") + ext));
            }
        } else {
            out.push_back(base);
        }
        return out;
    }
    if (from.extension() == ".py") {
        std::replace(spec.begin(), spec.end(), '.', '/');
        fs::path base = root / platform::path_from_utf8(spec);
        out.push_back(platform::path_from_utf8(platform::path_to_utf8(base) + ".py"));
        out.push_back(base / "__init__.py");
    }
    return out;
}

// Tarjan SCC over the memoized import graph. Components larger than one member
// plus self-importing singletons are returned (FIX-034 self-loop detection).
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
        auto it = graph.resolved_imports.find(v);
        if (it != graph.resolved_imports.end()) {
            for (const auto& w : it->second) {
                if (w.empty()) continue;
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
            bool self_loop = false;
            if (component.size() == 1) {
                const auto res = graph.resolved_imports.find(component.front());
                self_loop = res != graph.resolved_imports.end() &&
                            std::find(res->second.begin(), res->second.end(),
                                      component.front()) != res->second.end();
            }
            if (component.size() > 1 || self_loop) result.push_back(std::move(component));
        }
    };
    for (const auto& [file, unused] : graph.imports) {
        (void)unused;
        if (!index.contains(file)) visit(file);
    }
    return result;
}

// Formats one SCC: a single directed cycle covering every member prints as the
// forward chain `a -> b -> c -> a`; anything else lists the actual intra-SCC
// edges so no invented edge is ever shown (FIX-034). Self-loops print `v -> v`.
std::string format_cycle(const Graph& graph, const std::vector<std::string>& component) {
    const std::set<std::string> members(component.begin(), component.end());
    std::vector<std::pair<std::string, std::string>> edges;
    for (const auto& u : component) {
        const auto found = graph.resolved_imports.find(u);
        if (found == graph.resolved_imports.end()) continue;
        for (const auto& w : found->second) {
            if (!w.empty() && members.contains(w)) edges.emplace_back(u, w);
        }
    }
    std::sort(edges.begin(), edges.end());
    const bool self_loop =
        std::any_of(edges.begin(), edges.end(),
                    [](const auto& edge) { return edge.first == edge.second; });
    if (!self_loop && edges.size() == component.size()) {
        std::map<std::string, std::string> next;
        bool unique_out = true;
        for (const auto& [u, w] : edges) {
            if (!next.emplace(u, w).second) {
                unique_out = false;
                break;
            }
        }
        if (unique_out) {
            std::vector<std::string> order;
            std::set<std::string> seen;
            std::string cur = *members.begin();
            bool ok = true;
            for (std::size_t i = 0; i < component.size(); ++i) {
                if (!seen.insert(cur).second) {
                    ok = false;
                    break;
                }
                order.push_back(cur);
                const auto n = next.find(cur);
                if (n == next.end()) {
                    ok = false;
                    break;
                }
                cur = n->second;
            }
            if (ok && cur == *members.begin() && seen.size() == component.size()) {
                std::string out = "- ";
                for (const auto& member : order) out += member + " -> ";
                out += order.front() + "\n";
                return out;
            }
        }
    }
    std::string out;
    if (edges.empty()) {
        // Defensive fallback: an SCC without recorded intra edges should not
        // happen; print the reversed pop order rather than dropping the cycle.
        out += "- ";
        for (auto it = component.rbegin(); it != component.rend(); ++it) out += *it + " -> ";
        out += component.back() + "\n";
        return out;
    }
    for (const auto& [u, w] : edges) out += "- " + u + " -> " + w + "\n";
    return out;
}

std::string outline_text(const fs::path& root, const std::vector<fs::path>& files,
                         std::size_t skipped_oversized, std::uint64_t max_file_bytes) {
    std::string out = "## Outline\n";
    // Summary first: max_tokens truncation must never drop it (FIX-077).
    if (skipped_oversized > 0) {
        out += "- Skipped " + std::to_string(skipped_oversized) + " oversized files (>" +
               std::to_string(max_file_bytes) + " bytes)\n";
    }
    for (const auto& path : files) {
        const auto entries = AstEngine::instance().outline(path);
        if (entries.empty()) continue;
        out += "\n### " + file_key(root, path) + "\n";
        for (const auto& entry : entries) {
            out += "- " + std::string(entry.exported ? "exported " : "") + entry.kind + " `" +
                   entry.name + "` L" + std::to_string(entry.start_line) + "-" +
                   std::to_string(entry.end_line) + ": `" + entry.signature + "`\n";
        }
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
        out += "\n### " + file_key(root, path) + "\n";
        for (const auto& hit : hits) {
            if (hit.kind == "definition") ++definitions;
            else ++usages;
            out += "- " + hit.kind + " L" + std::to_string(hit.line) +
                   (hit.scope.empty() ? "" : " in `" + hit.scope + "`") + "\n";
        }
    }
    out += "\nDefinitions: " + std::to_string(definitions) + ", usages: " + std::to_string(usages) +
           "\n";
    return out;
}

// O(1) disambiguation via the precomputed name index (FIX-034): the bare name
// when unique, otherwise the full key (A::run / B::run stay distinguishable;
// module pseudo-nodes and external @keys print in full).
std::string display_node(const Graph& graph, const std::string& key) {
    if (key.starts_with('@')) return key.substr(1);
    const auto sep = key.rfind("::");
    if (sep == std::string::npos) return key;
    const std::string name = key.substr(sep + 2);
    const auto found = graph.name_counts.find(name);
    if (found != graph.name_counts.end() && found->second == 1) return name;
    return key;
}

// Root set for a symbol filter: exact `file::symbol` key, `Type::method`
// suffix, bare name, or the external `@symbol` placeholder (FIX-034).
std::set<std::string> symbol_roots(const Graph& graph, const std::string& symbol) {
    std::set<std::string> roots;
    if (symbol.empty()) {
        for (const auto& [key, definitions] : graph.definitions) {
            (void)definitions;
            roots.insert(key);
        }
        return roots;
    }
    if (graph.definitions.contains(symbol)) roots.insert(symbol);
    for (const auto& [key, definitions] : graph.definitions) {
        (void)definitions;
        if (key.ends_with("::" + symbol)) roots.insert(key);
    }
    if (roots.empty()) roots.insert("@" + symbol);
    return roots;
}

std::string call_graph_text(const Graph& graph, int depth, const std::string& symbol) {
    std::string out = "## Call graph (depth " + std::to_string(depth) + ")\n";
    // Summary first so max_tokens truncation never drops it (FIX-077).
    out += "Files scanned: " + std::to_string(graph.files.size()) + "\n";

    const std::set<std::string> roots = symbol_roots(graph, symbol);
    if (!symbol.empty()) {
        // Named roots are listed explicitly so a symbol query always shows
        // what it matched even when no edges exist (qualified keys stay
        // visible for duplicate names).
        out += "\n### Matched symbols\n";
        for (const auto& root_name : roots) {
            out += "- `" + display_node(graph, root_name) + "`\n";
        }
    }
    std::set<std::pair<std::string, std::string>> emitted;
    std::deque<std::pair<std::string, int>> pending;

    out += "\n### Callees\n";
    for (const auto& root_name : roots) pending.emplace_back(root_name, 0);
    while (!pending.empty()) {
        auto [name, level] = pending.front();
        pending.pop_front();
        if (level >= depth) continue;
        const auto it = graph.callees.find(name);
        if (it == graph.callees.end()) continue;
        for (const auto& callee : it->second) {
            if (!emitted.emplace(name, callee).second) continue;
            out += "- `" + display_node(graph, name) + "` -> `" + display_node(graph, callee) +
                   "`\n";
            pending.emplace_back(callee, level + 1);
        }
    }

    if (!symbol.empty()) {
        // Symbol queries print both directions and never dump the global
        // unreferenced list (FIX-034).
        out += "\n### Callers\n";
        emitted.clear();
        for (const auto& root_name : roots) pending.emplace_back(root_name, 0);
        while (!pending.empty()) {
            auto [name, level] = pending.front();
            pending.pop_front();
            if (level >= depth) continue;
            const auto it = graph.callers.find(name);
            if (it == graph.callers.end()) continue;
            for (const auto& caller : it->second) {
                if (!emitted.emplace(caller, name).second) continue;
                out += "- `" + display_node(graph, caller) + "` -> `" + display_node(graph, name) +
                       "`\n";
                pending.emplace_back(caller, level + 1);
            }
        }
    } else {
        std::string dead;
        for (const auto& [name, definitions] : graph.definitions) {
            (void)definitions;
            if (name.starts_with('<') || name.ends_with("::<")) continue;
            if (!graph.callers.contains(name)) dead += "- `" + display_node(graph, name) + "`\n";
        }
        if (!dead.empty()) out += "\n### Unreferenced functions\n" + dead;
    }
    return out;
}

std::string dependencies_text(const fs::path& root, const Graph& graph, bool include_external) {
    std::string out = "## Dependencies\n";
    // Cycles summary first: max_tokens truncation must never drop it
    // (FIX-077).
    const auto cycles = strongly_connected(graph);
    if (cycles.empty()) {
        out += "Cycles: none\n";
    } else {
        out += "### Cycles\n";
        for (const auto& cycle : cycles) out += format_cycle(graph, cycle);
        out += "\n";
    }
    static const std::vector<std::string> kNoResolved;
    for (const auto& file : graph.files) {
        const std::string fk = file_key(root, file);
        const auto found = graph.imports.find(fk);
        if (found == graph.imports.end()) continue;
        const auto res_found = graph.resolved_imports.find(fk);
        const std::vector<std::string>& resolved =
            res_found != graph.resolved_imports.end() ? res_found->second : kNoResolved;
        out += "- `" + fk + "` ->";
        bool any = false;
        for (std::size_t i = 0; i < found->second.size(); ++i) {
            static const std::string kExternal;
            const std::string& target = i < resolved.size() ? resolved[i] : kExternal;
            if (target.empty()) {
                if (!include_external) continue;
                out += " `" + found->second[i] + "`";
            } else {
                out += " `" + target + "`";
            }
            any = true;
        }
        if (!any) out += " (none)";
        out += "\n";
    }
    return out;
}

// Changed files vs HEAD, including deletions (D) and rename old paths (-M) so
// broken importers of removed/moved files reach impact (FIX-077). Diagnostics
// for git failure/timeout go to `diag` instead of failing silently.
std::vector<fs::path> changed_files(const fs::path& root, std::string* diag) {
    const std::wstring git = platform::resolve_executable(L"git");
    std::vector<fs::path> files;
    if (git.empty()) return files;  // git unavailable: no changed-file list
    std::string root_error;
    const fs::path repo_root = git_repo_root(root, root_error);
    if (repo_root.empty()) return files;
    platform::ProcessSpec spec;
    spec.command = git;
    spec.args = {L"diff", L"--name-status", L"-z", L"-M", L"--diff-filter=ACMRD", L"HEAD"};
    spec.cwd = repo_root.wstring();
    platform::ProcessResult result;
    try {
        result = platform::ProcessRunner::run(spec);
    } catch (const std::exception& e) {
        if (diag != nullptr) {
            *diag += std::string("- Warning: git diff failed: ") + e.what() + "\n";
        }
        return files;
    }
    if (result.timed_out) {
        if (diag != nullptr) {
            *diag += "- Warning: git diff timed out; changed-file list may be incomplete.\n";
        }
        return files;
    }
    if (result.exit_code != 0) {
        if (diag != nullptr) {
            std::string err = result.stderr_text;
            const auto nl = err.find_first_of("\r\n");
            if (nl != std::string::npos) err.resize(nl);
            *diag += "- Warning: git diff failed (exit " + std::to_string(result.exit_code) + ")" +
                     (err.empty() ? std::string{} : ": " + err) + "\n";
        }
        return files;
    }
    auto read_token = [&](std::size_t& pos) -> std::string {
        const std::size_t end = result.stdout_text.find('\0', pos);
        if (end == std::string::npos) {
            pos = result.stdout_text.size();
            return {};
        }
        std::string token = result.stdout_text.substr(pos, end - pos);
        pos = end + 1;
        return token;
    };
    std::size_t pos = 0;
    while (pos < result.stdout_text.size()) {
        const std::string status = read_token(pos);
        if (status.empty()) break;
        const std::string first = read_token(pos);
        std::string second;
        if (status.front() == 'R' || status.front() == 'C') second = read_token(pos);
        // -z name-status: single paths, or `R<score> <old> <new>`; the old
        // (source) path no longer exists but its importers are broken.
        for (const std::string& rel : {first, second}) {
            if (rel.empty()) continue;
            const fs::path canon =
                platform::canonical_or_lexical(repo_root / platform::path_from_utf8(rel));
            if (!path_is_within(root, canon)) continue;
            if (ast::is_supported_source(canon)) files.push_back(canon);
        }
    }
    return files;
}

std::string impact_text(const fs::path& root, const Graph& graph, const std::string& symbol,
                        bool git_diff, const fs::path& target, int depth) {
    std::string out = "## Impact\n";
    std::set<std::string> changed;
    if (git_diff) {
        std::string diag;
        for (const auto& file : changed_files(root, &diag)) {
            changed.insert(file_key(root, file));
            out += "- Changed file: `" + file_key(root, file) + "`\n";
        }
        if (changed.empty()) out += "- No changed files (git unavailable or no changes).\n";
        out += diag;
    } else if (!target.empty()) {
        const fs::path confined = confine_to_directory(root, target);
        std::error_code ec;
        if (fs::is_directory(platform::path_for_io(confined), ec)) {
            // Directory target: every file under it seeds the reverse walk
            // (FIX-026 step 3).
            for (const auto& file : graph.files) {
                if (path_is_within(confined, file)) changed.insert(file_key(root, file));
            }
        } else {
            changed.insert(file_key(root, confined));
        }
    }
    // Dedupes every emitted edge: symbol-caller hops, reverse importers, and
    // broken-importer reports (FIX-077 step 3).
    std::set<std::pair<std::string, std::string>> emitted;
    if (!symbol.empty()) {
        const std::set<std::string> roots = symbol_roots(graph, symbol);
        std::set<std::string> seen(roots.begin(), roots.end());
        std::deque<std::pair<std::string, int>> pending;
        for (const auto& root_name : roots) pending.emplace_back(root_name, 0);
        while (!pending.empty()) {
            auto [name, hop] = pending.front();
            pending.pop_front();
            const auto it = graph.callers.find(name);
            if (it == graph.callers.end()) continue;
            for (const auto& caller : it->second) {
                if (emitted.emplace(caller, name).second) {
                    out += "- Caller (hop " + std::to_string(hop + 1) + "): `" +
                           display_node(graph, caller) + "` -> `" + display_node(graph, name) +
                           "`\n";
                }
                if (hop + 1 < depth && seen.insert(caller).second) {
                    pending.emplace_back(caller, hop + 1);
                }
            }
        }
    }
    // Reverse-importer walk over memoized resolutions (all file_key keys).
    std::map<std::string, std::vector<std::string>> reverse;
    for (const auto& [fk, resolved] : graph.resolved_imports) {
        for (const auto& target_key : resolved) {
            if (target_key.empty()) continue;
            auto& importers = reverse[target_key];
            if (std::find(importers.begin(), importers.end(), fk) == importers.end()) {
                importers.push_back(fk);
            }
        }
    }
    std::set<std::string> file_keys;
    for (const auto& file : graph.files) file_keys.insert(file_key(root, file));
    std::set<std::string> visited;
    std::deque<std::string> pending;
    for (const auto& file : graph.files) {
        const std::string fk = file_key(root, file);
        if (changed.contains(fk)) pending.push_back(fk);
    }
    while (!pending.empty()) {
        const std::string current = pending.front();
        pending.pop_front();
        if (!visited.insert(current).second) continue;
        const auto found = reverse.find(current);
        if (found == reverse.end()) continue;
        for (const auto& importer : found->second) {
            if (emitted.emplace(importer, current).second) {
                out += "- Reverse importer: `" + importer + "` -> `" + current + "`\n";
            }
            pending.push_back(importer);
        }
    }
    // Changed files that are no longer part of the graph (deleted or renamed
    // away): report importers whose spec would have pointed at them (FIX-077
    // broken importers).
    for (const auto& missing : changed) {
        if (file_keys.contains(missing)) continue;
        for (const auto& file : graph.files) {
            const std::string fk = file_key(root, file);
            const auto specs_it = graph.imports.find(fk);
            if (specs_it == graph.imports.end()) continue;
            for (const auto& spec : specs_it->second) {
                bool matched = false;
                for (const fs::path& candidate : import_candidates(root, file, spec)) {
                    std::error_code ec;
                    if (!path_is_within(root, candidate)) continue;
                    if (file_key(root, platform::canonical_or_lexical(candidate)) != missing) {
                        continue;
                    }
                    if (emitted.emplace(fk, missing).second) {
                        out += "- Reverse importer: `" + fk + "` -> `" + missing + "`\n";
                    }
                    matched = true;
                    break;
                }
                if (matched) break;
            }
        }
    }
    if (out.find('\n') == out.size() - 1) out += "- No impact data available.\n";
    return out;
}

mcp::ToolResult run(const mcp::json& args, mcp::ServerContext& ctx) {
    const std::string action = arg_string(args, "action");
    if (action != "outline" && action != "references" && action != "call_graph" &&
        action != "dependencies" && action != "impact") {
        throw ToolError("invalid action '" + action +
                        "' (expected outline, references, call_graph, dependencies, impact)");
    }
    const std::string target = arg_string(args, "target_path");

    // FIX-026: the workspace root never narrows to target_path; precedence is
    // VIBEZOO_WORKSPACE_ROOT -> ctx.workspace_root -> cwd.
    const auto env_root = platform::getenv_utf8("VIBEZOO_WORKSPACE_ROOT");
    fs::path root;
    if (env_root && !env_root->empty()) {
        root = resolve_workspace_root(std::nullopt);
    } else if (!ctx.workspace_root.empty()) {
        root = platform::canonical_or_lexical(platform::path_from_utf8(ctx.workspace_root));
        if (root.empty()) throw ToolError("workspace root is empty");
    } else {
        root = resolve_workspace_root(std::nullopt);
    }

    const auto& configured = settings::instance().code_graph;
    // Relative target_path resolves against the workspace root (not the
    // process cwd), so root != cwd workspaces behave identically.
    fs::path target_path;
    if (!target.empty()) {
        const fs::path raw = platform::path_from_utf8(target);
        target_path = raw.is_absolute() ? raw : root / raw;
        const fs::path confined = confine_to_directory(root, target_path);
        std::error_code ec;
        if (!fs::exists(platform::path_for_io(confined), ec)) {
            throw ToolError("file not found: " + platform::path_to_utf8(confined));
        }
    }
    const bool target_is_file = [&] {
        if (target_path.empty()) return false;
        std::error_code ec;
        return fs::is_regular_file(
            platform::path_for_io(confine_to_directory(root, target_path)), ec);
    }();

    std::size_t skipped_oversized = 0;
    ast::WalkOptions walk_options;
    walk_options.exclude = configured.exclude;
    walk_options.max_file_bytes = configured.max_file_bytes;
    walk_options.skipped_oversized = &skipped_oversized;

    std::vector<fs::path> files;
    if (action == "dependencies" || action == "impact" ||
        (action == "call_graph" && !target_is_file)) {
        // Workspace-wide actions walk the workspace exactly once and never
        // route through target_files() (FIX-026 step 2).
        files = ast::walk_workspace(root, "", true, {}, &walk_options);
    } else {
        files = target_files(root, target_path, walk_options);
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
            text = impact_text(root, graph, arg_string(args, "symbol"), arg_bool(args, "git_diff"),
                               target_path, arg_int(args, "depth", 2, 1, 10));
        }
    }
    text = truncate_to_tokens(text, static_cast<std::size_t>(arg_int(args, "max_tokens", 2000, 64,
                                                                    100000)));
    return {std::move(text), std::nullopt, "", false};
}

}  // namespace

mcp::ToolResult handle_code_graph(const mcp::json& args, mcp::ServerContext& ctx) {
    return run(args, ctx);
}

static const bool _reg_code_graph = mcp::ToolRegistry::instance().add("vz_code_graph", &handle_code_graph);

}  // namespace vibezoo::tools
