#include "tools/tool_code_graph.hpp"

#include <algorithm>
#include <cctype>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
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

std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool is_forbidden_code_graph_root(const fs::path& root) {
    const fs::path canon = platform::canonical_or_lexical(root);
    for (const char* name : {"ProgramFiles", "ProgramFiles(x86)", "SystemRoot"}) {
        if (const auto v = platform::getenv_utf8(name); v && !v->empty()) {
            const fs::path f = platform::canonical_or_lexical(platform::path_from_utf8(*v));
            if (path_is_within(f, canon)) return true;
        }
    }
#ifdef _WIN32
    if (canon.has_root_path() && canon.root_path() == canon) return true;
#else
    for (const char* p : {"/usr", "/System", "/Applications"}) {
        if (path_is_within(fs::path(p), canon)) return true;
    }
#endif
    const fs::path home = platform::home_dir();
    if (path_is_within(platform::vibezoo_home(), canon)) return true;
    if (path_is_within(home / "mcp-servers", canon)) return true;
    if (path_is_within(platform::executable_dir(), canon)) return true;
    return false;
}

std::string read_go_module_path(const fs::path& root) {
    const fs::path go_mod = root / "go.mod";
    std::error_code ec;
    if (!fs::is_regular_file(platform::path_for_io(go_mod), ec) || ec) return {};
    const auto text = platform::read_file_text(go_mod, 256 * 1024);
    if (!text) return {};
    std::istringstream in(*text);
    std::string line;
    while (std::getline(in, line)) {
        const auto start = line.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) continue;
        std::string_view sv(line.data() + start, line.size() - start);
        if (!sv.starts_with("module")) continue;
        sv.remove_prefix(6);
        if (sv.empty() || (sv.front() != ' ' && sv.front() != '\t')) continue;
        const auto mod_start = sv.find_first_not_of(" \t");
        if (mod_start == std::string_view::npos) continue;
        sv.remove_prefix(mod_start);
        const auto ws_end = sv.find_first_of(" \t\r\n");
        std::string mod = std::string(sv.substr(0, ws_end));
        if (const auto comment = mod.find("//"); comment != std::string::npos) {
            mod.resize(comment);
        }
        if (mod.size() >= 2 && mod.front() == '"' && mod.back() == '"') {
            mod = mod.substr(1, mod.size() - 2);
        }
        return mod;
    }
    return {};
}

fs::path resolve_import(const fs::path& root, const fs::path& from, std::string spec,
                        std::string_view go_module = {});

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
    const std::string go_module = read_go_module_path(graph.root);
    for (const auto& path : files) {
        const std::string fk = file_key(graph.root, path);
        const auto specs_it = graph.imports.find(fk);
        if (specs_it == graph.imports.end()) continue;
        auto& resolved = graph.resolved_imports[fk];
        resolved.resize(specs_it->second.size());
        for (std::size_t i = 0; i < specs_it->second.size(); ++i) {
            const fs::path target =
                resolve_import(graph.root, path, specs_it->second[i], go_module);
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

// Existence-independent candidates of an import spec across all 7 languages,
// shared as the single source of truth by resolve_import() and impact_text().
std::vector<fs::path> import_candidates(const fs::path& root, const fs::path& from,
                                        std::string spec, std::string_view go_module = {}) {
    std::vector<fs::path> out;
    if (spec.empty() || spec.starts_with('@') || spec.starts_with("node:")) return out;

    const auto strip_spec_delims = [](std::string& s) {
        while (!s.empty() && (s.front() == '<' || s.front() == '"' || s.front() == '\'')) {
            s.erase(s.begin());
        }
        while (!s.empty() && (s.back() == '>' || s.back() == '"' || s.back() == '\'')) {
            s.pop_back();
        }
    };
    const auto push_relative_js_ts = [&](const fs::path& base) {
        const std::string base_ext = lower_ascii(platform::path_to_utf8(base.extension()));
        if (base_ext.empty()) {
            const std::string base_utf8 = platform::path_to_utf8(base);
            for (const char* ext : {".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".mjs", ".cjs"}) {
                out.push_back(platform::path_from_utf8(base_utf8 + ext));
            }
            out.push_back(base);
            for (const char* ext : {".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".mjs", ".cjs"}) {
                out.push_back(base / platform::path_from_utf8(std::string("index") + ext));
            }
            return;
        }
        if (base_ext == ".js" || base_ext == ".jsx" || base_ext == ".mjs" || base_ext == ".cjs") {
            const std::string stem_utf8 =
                platform::path_to_utf8(base.parent_path() / base.stem());
            if (base_ext == ".js") {
                for (const char* ext : {".ts", ".tsx", ".mts", ".cts"}) {
                    out.push_back(platform::path_from_utf8(stem_utf8 + ext));
                }
            } else if (base_ext == ".jsx") {
                for (const char* ext : {".tsx", ".ts"}) {
                    out.push_back(platform::path_from_utf8(stem_utf8 + ext));
                }
            } else if (base_ext == ".mjs") {
                for (const char* ext : {".mts", ".ts"}) {
                    out.push_back(platform::path_from_utf8(stem_utf8 + ext));
                }
            } else if (base_ext == ".cjs") {
                for (const char* ext : {".cts", ".ts"}) {
                    out.push_back(platform::path_from_utf8(stem_utf8 + ext));
                }
            }
        }
        out.push_back(base);
    };

    const std::string from_ext = lower_ascii(platform::path_to_utf8(from.extension()));

    // JS / TS
    if (from_ext == ".ts" || from_ext == ".tsx" || from_ext == ".mts" || from_ext == ".cts" ||
        from_ext == ".js" || from_ext == ".jsx" || from_ext == ".mjs" || from_ext == ".cjs") {
        if (!spec.starts_with('.') && !spec.starts_with('/')) return out;
        strip_spec_delims(spec);
        if (spec.empty()) return out;
        const fs::path base = spec.starts_with('/')
                                  ? root / platform::path_from_utf8(spec.substr(1))
                                  : from.parent_path() / platform::path_from_utf8(spec);
        push_relative_js_ts(base);
        return out;
    }

    // Python (.py / .pyi)
    if (from_ext == ".py" || from_ext == ".pyi") {
        strip_spec_delims(spec);
        if (spec.empty()) return out;
        std::size_t dots = 0;
        while (dots < spec.size() && spec[dots] == '.') ++dots;
        if (dots >= 1) {
            fs::path dir = from.parent_path();
            for (std::size_t i = 1; i < dots; ++i) {
                const fs::path parent = dir.parent_path();
                if (parent.empty() || parent == dir || !path_is_within(root, parent)) {
                    return out;
                }
                dir = parent;
            }
            std::string rest = spec.substr(dots);
            std::replace(rest.begin(), rest.end(), '.', '/');
            if (rest.empty()) {
                out.push_back(dir / "__init__.py");
            } else {
                const fs::path base = dir / platform::path_from_utf8(rest);
                out.push_back(platform::path_from_utf8(platform::path_to_utf8(base) + ".py"));
                out.push_back(base / "__init__.py");
            }
            return out;
        }
        std::replace(spec.begin(), spec.end(), '.', '/');
        const fs::path rel = platform::path_from_utf8(spec);
        for (const fs::path& origin : {from.parent_path(), root}) {
            const fs::path base = origin / rel;
            out.push_back(platform::path_from_utf8(platform::path_to_utf8(base) + ".py"));
            out.push_back(base / "__init__.py");
        }
        return out;
    }

    // C / C++
    if (from_ext == ".c" || from_ext == ".h" || from_ext == ".cpp" || from_ext == ".hpp" ||
        from_ext == ".cc" || from_ext == ".cxx" || from_ext == ".hh") {
        if (spec.starts_with('<')) return out;
        strip_spec_delims(spec);
        if (spec.empty()) return out;
        const fs::path rel = platform::path_from_utf8(spec);
        out.push_back(from.parent_path() / rel);
        out.push_back(root / rel);
        out.push_back(root / "include" / rel);
        out.push_back(root / "src" / rel);
        return out;
    }

    // Rust
    if (from_ext == ".rs") {
        const auto is_mod_name = [](std::string_view name) {
            if (name.empty() || name == "." || name == "..") return false;
            return name.find_first_of("/\\: \t\r\n") == std::string_view::npos;
        };
        if (spec.starts_with("mod:")) {
            const std::string mod = spec.substr(4);
            if (!is_mod_name(mod)) return out;
            out.push_back(from.parent_path() / platform::path_from_utf8(mod + ".rs"));
            out.push_back(from.parent_path() / platform::path_from_utf8(mod) / "mod.rs");
            const std::string fname = lower_ascii(platform::path_to_utf8(from.filename()));
            if (fname != "mod.rs" && fname != "lib.rs" && fname != "main.rs") {
                const fs::path sub = from.parent_path() / from.stem();
                out.push_back(sub / platform::path_from_utf8(mod + ".rs"));
                out.push_back(sub / platform::path_from_utf8(mod) / "mod.rs");
            }
            return out;
        }
        if (spec.starts_with("crate::") || spec.starts_with("self::") ||
            spec.starts_with("super::")) {
            std::vector<fs::path> bases;
            std::string_view rest = spec;
            if (rest.starts_with("crate::")) {
                rest.remove_prefix(7);
                bases.push_back(root / "src");
                bases.push_back(root);
            } else if (rest.starts_with("self::")) {
                rest.remove_prefix(6);
                bases.push_back(from.parent_path());
                const std::string fname = lower_ascii(platform::path_to_utf8(from.filename()));
                if (fname != "mod.rs" && fname != "lib.rs" && fname != "main.rs") {
                    bases.push_back(from.parent_path() / from.stem());
                }
            } else {
                fs::path dir = from.parent_path();
                while (rest.starts_with("super::")) {
                    rest.remove_prefix(7);
                    const fs::path parent = dir.parent_path();
                    if (parent.empty() || parent == dir || !path_is_within(root, parent)) {
                        return out;
                    }
                    dir = parent;
                }
                bases.push_back(std::move(dir));
            }
            // Extract up to two leading module path segments before `{`, `*`, or ` as `.
            const auto stop = rest.find_first_of("{* \t\r\n");
            if (stop != std::string_view::npos) rest = rest.substr(0, stop);
            std::vector<std::string> segs;
            while (!rest.empty() && segs.size() < 2) {
                const auto sep = rest.find("::");
                const std::string_view seg =
                    sep == std::string_view::npos ? rest : rest.substr(0, sep);
                if (!is_mod_name(seg)) break;
                segs.emplace_back(seg);
                if (sep == std::string_view::npos) break;
                rest.remove_prefix(sep + 2);
            }
            for (const fs::path& base : bases) {
                if (segs.size() >= 2) {
                    const fs::path s1 = base / platform::path_from_utf8(segs[0]);
                    out.push_back(s1 / platform::path_from_utf8(segs[1] + ".rs"));
                    out.push_back(s1 / platform::path_from_utf8(segs[1]) / "mod.rs");
                }
                if (!segs.empty()) {
                    out.push_back(base / platform::path_from_utf8(segs[0] + ".rs"));
                    out.push_back(base / platform::path_from_utf8(segs[0]) / "mod.rs");
                }
            }
            return out;
        }
        return out;
    }

    // Go internal module imports (via go.mod)
    if (from_ext == ".go") {
        strip_spec_delims(spec);
        if (spec.empty() || go_module.empty()) return out;
        const std::string mod_prefix = std::string(go_module) + "/";
        if (spec != go_module && !spec.starts_with(mod_prefix)) return out;
        const std::string sub =
            spec.size() == go_module.size() ? std::string{} : spec.substr(mod_prefix.size());
        const fs::path pkg_dir = sub.empty() ? root : root / platform::path_from_utf8(sub);
        if (!path_is_within(root, platform::canonical_or_lexical(pkg_dir))) return out;
        std::error_code ec;
        const fs::path io_dir = platform::path_for_io(pkg_dir);
        if (!fs::is_directory(io_dir, ec) || ec) return out;
        std::vector<fs::path> non_test;
        std::vector<fs::path> test_files;
        fs::directory_iterator it(io_dir, fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) continue;
            const fs::path p = it->path();
            const std::string name = lower_ascii(platform::path_to_utf8(p.filename()));
            if (!name.ends_with(".go")) continue;
            if (name.ends_with("_test.go")) {
                test_files.push_back(pkg_dir / p.filename());
            } else {
                non_test.push_back(pkg_dir / p.filename());
            }
        }
        std::sort(non_test.begin(), non_test.end());
        if (!non_test.empty()) {
            out.push_back(non_test.front());
        } else {
            std::sort(test_files.begin(), test_files.end());
            if (!test_files.empty()) out.push_back(test_files.front());
        }
        return out;
    }

    // Fallback for other extensions using relative or workspace-root paths
    if (spec.starts_with('.') || spec.starts_with('/') || spec.starts_with('<')) {
        strip_spec_delims(spec);
        if (spec.empty()) return out;
        const fs::path base = spec.starts_with('/')
                                  ? root / platform::path_from_utf8(spec.substr(1))
                                  : from.parent_path() / platform::path_from_utf8(spec);
        if (base.extension().empty()) {
            const std::string base_utf8 = platform::path_to_utf8(base);
            for (const char* ext : {".ts", ".tsx", ".js", ".jsx", ".mjs", ".cjs", ".py", ".go",
                                    ".rs", ".cpp", ".hpp", ".h", ".cc", ".cxx"}) {
                out.push_back(platform::path_from_utf8(base_utf8 + ext));
            }
            out.push_back(base);
            for (const char* ext : {".ts", ".tsx", ".js", ".py"}) {
                out.push_back(base / platform::path_from_utf8(std::string("index") + ext));
            }
        } else {
            out.push_back(base);
        }
    }
    return out;
}

fs::path resolve_import(const fs::path& root, const fs::path& from, std::string spec,
                        std::string_view go_module) {
    const auto try_confined_file = [&](const fs::path& cand) -> fs::path {
        const fs::path canon = platform::canonical_or_lexical(cand);
        if (!path_is_within(root, canon)) return {};
        std::error_code ec;
        const fs::path io_p = platform::path_for_io(canon);
        if (!fs::is_regular_file(io_p, ec) || ec) return {};
        return canon;
    };
    for (const fs::path& cand : import_candidates(root, from, std::move(spec), go_module)) {
        const fs::path resolved = try_confined_file(cand);
        if (!resolved.empty()) return resolved;
    }
    return {};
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
    platform::ProcessSpec spec = make_hardened_git_spec(
        git, repo_root,
        {L"diff", L"--name-status", L"-z", L"-M", L"--diff-filter=ACMRD", L"HEAD"});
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
    const std::string go_module = read_go_module_path(root);
    for (const auto& missing : changed) {
        if (file_keys.contains(missing)) continue;
        for (const auto& file : graph.files) {
            const std::string fk = file_key(root, file);
            const auto specs_it = graph.imports.find(fk);
            if (specs_it == graph.imports.end()) continue;
            for (const auto& spec : specs_it->second) {
                bool matched = false;
                for (const fs::path& candidate : import_candidates(root, file, spec, go_module)) {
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
        if (is_forbidden_code_graph_root(root)) {
            throw ToolError("forbidden workspace root: " + platform::path_to_utf8(root));
        }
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

    std::size_t skipped_oversized = 0;
    ast::WalkOptions walk_options;
    walk_options.exclude = configured.exclude;
    walk_options.max_file_bytes = configured.max_file_bytes;
    walk_options.skipped_oversized = &skipped_oversized;

    std::vector<fs::path> files;
    if (action == "dependencies" || action == "impact" ||
        (action == "call_graph" && target_path.empty())) {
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
