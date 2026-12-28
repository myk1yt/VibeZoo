#include "ast/ast_engine.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <system_error>

#include "platform/platform.hpp"

extern "C" {
const TSLanguage* tree_sitter_typescript(void);
const TSLanguage* tree_sitter_tsx(void);
const TSLanguage* tree_sitter_javascript(void);
const TSLanguage* tree_sitter_python(void);
const TSLanguage* tree_sitter_go(void);
const TSLanguage* tree_sitter_rust(void);
const TSLanguage* tree_sitter_cpp(void);
}

namespace vibezoo::ast {

AstEngine& AstEngine::instance() {
    static AstEngine engine;
    return engine;
}

static const bool _grammar_abi_checked = [] {
    AstEngine::instance().assert_grammars_compatible();
    return true;
}();

namespace {

using LangFn = const TSLanguage* (*)();

constexpr std::array<LangFn, static_cast<std::size_t>(Grammar::kCount)> kLangFns = {
    &tree_sitter_typescript, &tree_sitter_tsx,   &tree_sitter_javascript,
    &tree_sitter_python,     &tree_sitter_go,    &tree_sitter_rust,
    &tree_sitter_cpp,
};

constexpr std::array<std::string_view, static_cast<std::size_t>(Grammar::kCount)> kLangNames = {
    "typescript", "tsx", "javascript", "python", "go", "rust", "cpp",
};

const TSLanguage* language_for(Grammar g) {
    if (g == Grammar::kNone) return nullptr;
    const auto idx = static_cast<std::size_t>(g);
    return kLangFns[idx]();
}

struct ParserPool {
    std::array<TSParser*, static_cast<std::size_t>(Grammar::kCount)> parsers{};

    TSParser* get(Grammar g) {
        const auto idx = static_cast<std::size_t>(g);
        if (!parsers[idx]) {
            TSParser* p = ts_parser_new();
            if (!p) throw std::runtime_error("ts_parser_new failed");
            if (!ts_parser_set_language(p, language_for(g))) {
                ts_parser_delete(p);
                throw std::runtime_error(std::string("ts_parser_set_language failed for ") +
                                         std::string(kLangNames[idx]));
            }
            parsers[idx] = p;
        }
        return parsers[idx];
    }

    ~ParserPool() {
        for (TSParser* p : parsers) {
            if (p) ts_parser_delete(p);
        }
    }
};

thread_local ParserPool t_pool;

std::string_view node_type(TSNode n) {
    return ts_node_is_null(n) ? std::string_view{} : std::string_view(ts_node_type(n));
}

bool type_in(TSNode n, std::initializer_list<std::string_view> types) {
    const std::string_view t = node_type(n);
    for (const std::string_view s : types) {
        if (t == s) return true;
    }
    return false;
}

bool is_identifier_type(std::string_view t) {
    return t == "identifier" || t == "property_identifier" ||
           t == "shorthand_property_identifier" || t == "shorthand_property_identifier_pattern" ||
           t == "type_identifier" || t == "field_identifier";
}

void walk_named(TSNode node, const std::function<void(TSNode)>& fn) {
    fn(node);
    const std::uint32_t count = ts_node_named_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        walk_named(ts_node_named_child(node, i), fn);
    }
}

void walk_with_decision_depth(TSNode node, std::initializer_list<std::string_view> decisions,
                              const std::function<void(TSNode, std::size_t)>& fn,
                              std::size_t depth = 0) {
    if (type_in(node, decisions)) ++depth;
    fn(node, depth);
    const std::uint32_t count = ts_node_named_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        walk_with_decision_depth(ts_node_named_child(node, i), decisions, fn, depth);
    }
}

TSNode child_by_name(TSNode node, std::string_view name) {
    return ts_node_child_by_field_name(node, name.data(), static_cast<std::uint32_t>(name.size()));
}

TSNode find_declarator_name(TSNode node) {
    if (ts_node_is_null(node)) return {};
    if (is_identifier_type(node_type(node))) return node;
    if (TSNode name = child_by_name(node, "name"); !ts_node_is_null(name) &&
        is_identifier_type(node_type(name))) {
        return name;
    }
    if (TSNode declarator = child_by_name(node, "declarator"); !ts_node_is_null(declarator)) {
        return find_declarator_name(declarator);
    }
    const std::uint32_t count = ts_node_named_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (type_in(child, {"function_declarator", "pointer_declarator", "reference_declarator",
                            "parenthesized_declarator", "qualified_identifier", "template_function",
                            "struct_declarator", "array_declarator"})) {
            if (TSNode name = find_declarator_name(child); !ts_node_is_null(name)) return name;
        }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (is_identifier_type(node_type(child))) return child;
    }
    return {};
}

TSNode find_declared_name(TSNode node) {
    if (ts_node_is_null(node)) return {};
    if (is_identifier_type(node_type(node))) return node;
    if (TSNode name = child_by_name(node, "name"); !ts_node_is_null(name) &&
        is_identifier_type(node_type(name))) {
        return name;
    }
    if (TSNode declarator = child_by_name(node, "declarator"); !ts_node_is_null(declarator)) {
        return find_declarator_name(declarator);
    }
    const std::uint32_t count = ts_node_named_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (is_identifier_type(node_type(child))) return child;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (type_in(child, {"declarator", "function_declarator", "pointer_declarator",
                            "reference_declarator", "parenthesized_declarator", "qualified_identifier",
                            "template_function", "struct_declarator", "array_declarator"})) {
            if (TSNode name = find_declarator_name(child); !ts_node_is_null(name)) return name;
        }
        if (type_in(child, {"template_declaration", "decorated_definition"})) {
            if (TSNode name = find_declared_name(child); !ts_node_is_null(name)) return name;
        }
    }
    return {};
}

std::string node_text(TSNode node, std::string_view source) {
    const std::uint32_t start = ts_node_start_byte(node);
    const std::uint32_t end = ts_node_end_byte(node);
    if (end > source.size() || start > end) return {};
    return std::string(source.substr(start, end - start));
}

std::string strip_quotes(std::string s) {
    while (!s.empty() && (s.front() == '"' || s.front() == '\'' || s.front() == '<')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == '"' || s.back() == '\'' || s.back() == '>')) {
        s.pop_back();
    }
    return s;
}

std::size_t line_1based(TSNode node) {
    return static_cast<std::size_t>(ts_node_start_point(node).row) + 1;
}

std::size_t end_line_inclusive(TSNode node) {
    const TSPoint end = ts_node_end_point(node);
    std::size_t row = static_cast<std::size_t>(end.row);
    if (end.column > 0) ++row;
    return row == 0 ? 1 : row;
}

constexpr std::initializer_list<std::string_view> kScopeTypes = {
    "function_declaration",  "function_definition", "function_item",     "method_definition",
    "method_declaration",    "method_invocation",   "arrow_function",    "generator_function",
    "generator_function_declaration",              "class_declaration", "class_definition",
    "class_specifier",       "interface_declaration",                 "trait_item",
    "impl_item",             "namespace_definition",                  "module",
    "lexical_declaration",
};

std::string scope_name_of(TSNode scope, std::string_view source) {
    if (node_type(scope) == "module") return {};
    if (type_in(scope, {"lexical_declaration", "variable_declaration"})) {
        for (TSNode n = ts_node_named_child(scope, 0); !ts_node_is_null(n);
             n = ts_node_next_named_sibling(n)) {
            if (type_in(n, {"variable_declarator", "variable_declaration"})) {
                TSNode name = find_declared_name(n);
                if (!ts_node_is_null(name)) return node_text(name, source);
            }
        }
    }
    if (TSNode name = find_declared_name(scope); !ts_node_is_null(name)) {
        return node_text(name, source);
    }
    return {};
}

constexpr std::initializer_list<std::string_view> kFunctionTypes = {
    "function_declaration",         "function_definition",
    "function_item",                "method_definition",
    "method_declaration",           "arrow_function",
    "generator_function",           "generator_function_declaration",
    "function_signature",           "lambda",
    "lambda_expression",
};

constexpr std::initializer_list<std::string_view> kClassTypes = {
    "class_declaration", "class_definition", "class_specifier",
    "interface_declaration", "trait_item", "struct_item", "enum_item",
};

bool is_export_wrapped(TSNode node) {
    for (TSNode parent = ts_node_parent(node); !ts_node_is_null(parent);
         parent = ts_node_parent(parent)) {
        if (type_in(parent, {"export_statement", "export_declaration"})) return true;
        if (!type_in(parent, {"variable_declarator", "lexical_declaration", "variable_declaration"})) break;
    }
    return false;
}

bool is_effectively_exported(TSNode node, std::string_view t) {
    if (is_export_wrapped(node)) return true;
    if (t == "function_item" || t == "struct_item" || t == "enum_item" || t == "trait_item" ||
        t == "impl_item" || t == "type_item") {
        return true;
    }
    TSNode parent = ts_node_parent(node);
    return !ts_node_is_null(parent) && node_type(parent) == "module";
}

std::string signature_of(TSNode node, std::string_view source) {
    if (!ts_node_is_null(ts_node_parent(node)) &&
        type_in(ts_node_parent(node), {"export_statement", "export_declaration"})) {
        node = ts_node_parent(node);
    }
    const std::uint32_t start = ts_node_start_byte(node);
    std::size_t end = source.size();
    const TSNode body = child_by_name(node, "body");
    if (!ts_node_is_null(body)) {
        end = ts_node_start_byte(body);
    } else {
        const auto brace = source.find('{', start);
        const auto newline = source.find('\n', start);
        if (brace != std::string_view::npos) end = brace;
        if (newline != std::string_view::npos && newline < end) end = newline;
    }
    while (end > start && (source[end - 1] == ' ' || source[end - 1] == '\t' ||
                           source[end - 1] == '\r' || source[end - 1] == '\n')) --end;
    return std::string(source.substr(start, end - start));
}

std::string outline_kind(TSNode node) {
    const std::string_view t = node_type(node);
    if (t == "class_declaration" || t == "class_definition" || t == "class_specifier") return "class";
    if (t == "interface_declaration") return "interface";
    if (t == "struct_item") return "struct";
    if (t == "enum_item" || t == "enum_declaration") return "enum";
    if (t == "trait_item") return "trait";
    if (t == "impl_item") return "impl";
    if (t == "method_definition" || t == "method_declaration") return "method";
    if (t == "type_alias_declaration" || t == "type_item" || t == "alias_declaration") return "type";
    if (t == "namespace_definition" || t == "module") return "namespace";
    return "function";
}

void collect_outline(TSNode node, std::string_view source, std::vector<OutlineEntry>& out) {
    const std::string_view t = node_type(node);
    if (type_in(node, {"lexical_declaration", "variable_declaration"})) {
        for (TSNode child = ts_node_named_child(node, 0); !ts_node_is_null(child);
             child = ts_node_next_named_sibling(child)) {
            TSNode name = find_declared_name(child);
            TSNode value = child_by_name(child, "value");
            if (ts_node_is_null(name) || !type_in(value, {"arrow_function", "function_expression", "function"})) continue;
            OutlineEntry entry;
            entry.name = node_text(name, source);
            entry.kind = "function";
            entry.exported = is_effectively_exported(node, t);
            entry.start_line = line_1based(node);
            entry.end_line = end_line_inclusive(value);
            entry.signature = signature_of(node, source);
            out.push_back(std::move(entry));
        }
        return;
    }
    if (type_in(node, kFunctionTypes) || type_in(node, kClassTypes) ||
        type_in(node, {"type_alias_declaration", "type_item", "namespace_definition",
                       "enum_declaration", "enum_item"})) {
        TSNode name = find_declared_name(node);
        if (!ts_node_is_null(name)) {
            std::string name_text = node_text(name, source);
            const std::size_t dot = name_text.rfind('.');
            if (dot != std::string::npos && dot + 1 < name_text.size()) {
                name_text = name_text.substr(dot + 1);
            }
            OutlineEntry e;
            e.name = std::move(name_text);
            e.kind = outline_kind(node);
            e.exported = is_effectively_exported(node, t);
            e.start_line = line_1based(node);
            e.end_line = end_line_inclusive(node);
            e.signature = signature_of(node, source);
            out.push_back(std::move(e));
            if (t != "function_definition" || node_type(child_by_name(node, "body")) != "block") return;
        }
    }
    const std::uint32_t count = ts_node_named_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        collect_outline(ts_node_named_child(node, i), source, out);
    }
}

// The direct logical operator token of a binary_expression node ("&&" /
// "||"), or empty for any other operator. Nested binary_expressions are
// separate nodes, so counting each node's own token never double-counts.
std::string logical_operator_token(TSNode node) {
    const std::uint32_t count = ts_node_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_child(node, i);
        if (ts_node_is_named(child)) continue;
        const std::string_view t = node_type(child);
        if (t == "&&" || t == "||") return std::string(t);
    }
    return {};
}

std::string callee_name(TSNode call, std::string_view source) {
    TSNode fn = child_by_name(call, "function");
    if (ts_node_is_null(fn)) fn = child_by_name(call, "name");
    if (!ts_node_is_null(fn)) {
        if (TSNode prop = child_by_name(fn, "property"); !ts_node_is_null(prop)) {
            return node_text(prop, source);
        }
        return node_text(fn, source);
    }
    return {};
}

}  // namespace

Grammar grammar_for_extension(std::string_view ext) {
    if (ext == ".ts" || ext == ".mts" || ext == ".cts") return Grammar::kTypescript;
    if (ext == ".tsx") return Grammar::kTsx;
    if (ext == ".js" || ext == ".mjs" || ext == ".cjs" || ext == ".jsx") return Grammar::kJavascript;
    if (ext == ".py" || ext == ".pyi") return Grammar::kPython;
    if (ext == ".go") return Grammar::kGo;
    if (ext == ".rs") return Grammar::kRust;
    if (ext == ".c" || ext == ".h" || ext == ".cpp" || ext == ".hpp" || ext == ".cc" ||
        ext == ".cxx" || ext == ".hh") return Grammar::kCpp;
    return Grammar::kNone;
}

bool is_supported_source(const std::filesystem::path& p) {
    std::string ext = platform::path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return grammar_for_extension(ext) != Grammar::kNone;
}

void AstEngine::assert_grammars_compatible() {
    std::call_once(abi_once_, [&] {
        for (std::size_t i = 0; i < kLangFns.size(); ++i) {
            const TSLanguage* lang = kLangFns[i]();
            const std::uint32_t version = ts_language_version(lang);
            if (version < TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION ||
                version > TREE_SITTER_LANGUAGE_VERSION) {
                throw std::runtime_error("grammar ABI mismatch: " + std::string(kLangNames[i]) +
                                         " reports language version " + std::to_string(version) +
                                         ", runtime supports " +
                                         std::to_string(TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION) +
                                         ".." + std::to_string(TREE_SITTER_LANGUAGE_VERSION));
            }
        }
    });
}

std::uint64_t AstEngine::mtime_of_ms(const std::filesystem::path& path) {
    std::error_code ec;
    const auto ft = std::filesystem::last_write_time(platform::path_for_io(path), ec);
    if (ec) return 0;
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(ft.time_since_epoch()).count());
}

TSTree* AstEngine::parse_source(const std::filesystem::path& path, std::string_view source) {
    assert_grammars_compatible();
    std::string ext = platform::path_to_utf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const Grammar grammar = grammar_for_extension(ext);
    if (grammar == Grammar::kNone || source.size() > 8 * 1024 * 1024) return nullptr;
    return ts_parser_parse_string(t_pool.get(grammar), nullptr, source.data(),
                                  static_cast<std::uint32_t>(source.size()));
}

std::shared_ptr<const AstEngine::CacheEntry> AstEngine::entry_for(const std::filesystem::path& path,
                                                                    Grammar g) {
    std::error_code ec;
    const std::uint64_t size = static_cast<std::uint64_t>(
        std::filesystem::file_size(platform::path_for_io(path), ec));
    if (ec) return nullptr;
    const std::uint64_t mtime = mtime_of_ms(path);
    const std::string key = platform::path_to_utf8(platform::canonical_or_lexical(path));

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = cache_.find(key);
        if (it != cache_.end() && it->second && it->second->mtime_ms == mtime &&
            it->second->size == size) {
            return it->second;
        }
    }

    auto text = platform::read_file_text(path, 8 * 1024 * 1024);
    if (!text) return nullptr;
    std::string local_text = std::move(*text);
    TSTree* raw = ts_parser_parse_string(t_pool.get(g), nullptr, local_text.data(),
                                         static_cast<std::uint32_t>(local_text.size()));
    if (!raw) return nullptr;

    auto entry = std::make_shared<CacheEntry>();
    entry->mtime_ms = mtime;
    entry->size = size;
    entry->text = std::move(local_text);
    entry->tree.reset(raw);
    std::lock_guard<std::mutex> lock(mutex_);
    auto& slot = cache_[key];
    if (slot && slot->mtime_ms == mtime && slot->size == size) return slot;
    slot = entry;
    return entry;
}

AstEngine::Snapshot AstEngine::snapshot(const std::filesystem::path& path) {
    assert_grammars_compatible();
    Grammar g;
    {
        std::string ext = platform::path_to_utf8(path.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        g = grammar_for_extension(ext);
    }
    if (g == Grammar::kNone) return {};
    const auto entry = entry_for(path, g);
    if (!entry || !entry->tree) return {};
    Snapshot snap;
    snap.owner = entry;
    snap.tree = entry->tree.get();
    snap.text = &entry->text;
    return snap;
}

AstEngine::Snapshot AstEngine::snapshot(const std::filesystem::path& path, std::string_view source) {
    assert_grammars_compatible();
    std::unique_ptr<TSTree, void (*)(TSTree*)> tree(parse_source(path, source), &ts_tree_delete);
    if (!tree) return {};
    auto entry = std::make_shared<CacheEntry>();
    entry->text.assign(source);
    entry->tree = std::move(tree);
    Snapshot snap;
    snap.owner = entry;
    snap.tree = entry->tree.get();
    snap.text = &entry->text;
    return snap;
}

std::vector<SymbolHit> AstEngine::find_identifier_nodes(const std::filesystem::path& path,
                                                        std::string_view symbol) {
    std::vector<SymbolHit> out;
    const Snapshot snap = snapshot(path);
    if (!snap) return out;
    const std::string* text = snap.text;
    const TSNode root = snap.root();
    const std::string needle(symbol);

    walk_named(root, [&](TSNode n) {
        if (!is_identifier_type(node_type(n))) return;
        bool excluded = false;
        for (TSNode p = ts_node_parent(n); !ts_node_is_null(p); p = ts_node_parent(p)) {
            if (type_in(p, {"comment", "string", "template_string", "string_literal",
                            "interpreted_string_literal", "raw_string_literal", "char_literal"})) {
                excluded = true;
                break;
            }
        }
        if (excluded) return;
        if (node_text(n, *text) != needle) return;
        SymbolHit hit;
        hit.name = needle;
        hit.start_byte = ts_node_start_byte(n);
        hit.end_byte = ts_node_end_byte(n);
        hit.line = line_1based(n);
        TSNode parent = ts_node_parent(n);
        hit.kind = "usage";
        if (!ts_node_is_null(parent)) {
            for (TSNode scope = parent; !ts_node_is_null(scope);
                 scope = ts_node_parent(scope)) {
                if (!type_in(scope, {"function_declaration", "class_declaration", "interface_declaration",
                                     "method_definition", "method_declaration", "type_alias_declaration",
                                     "function_item", "struct_item", "enum_item", "trait_item", "impl_item",
                                     "function_definition", "class_specifier", "field_declaration",
                                     "variable_declarator", "lexical_declaration"})) continue;
                TSNode declared = find_declared_name(scope);
                if (!ts_node_is_null(declared) && ts_node_start_byte(declared) <= ts_node_start_byte(n) &&
                    ts_node_end_byte(declared) >= ts_node_end_byte(n)) {
                    hit.kind = "definition";
                    break;
                }
                if (ts_node_start_byte(scope) < ts_node_start_byte(parent)) break;
            }
            if (hit.kind != "definition") {
                TSNode call = parent;
                if (type_in(parent, {"member_expression", "field_expression"})) call = ts_node_parent(parent);
                if (type_in(call, {"call_expression", "call"})) {
                    TSNode callee = child_by_name(call, "function");
                    if (ts_node_is_null(callee)) callee = child_by_name(call, "name");
                    if (ts_node_start_byte(callee) <= ts_node_start_byte(n) &&
                        ts_node_end_byte(callee) >= ts_node_end_byte(n)) hit.kind = "call";
                }
            }
            if (hit.kind != "definition" && hit.kind != "call") {
                if (node_type(n) == "type_identifier") hit.kind = "type";
                for (TSNode scope = parent; !ts_node_is_null(scope); scope = ts_node_parent(scope)) {
                    if (type_in(scope, {"type_annotation", "generic_type", "predefined_type", "type_arguments",
                                        "type_parameters", "union_type", "type_identifier"})) {
                        hit.kind = "type";
                        break;
                    }
                }
            }
        }
        TSNode scope = parent;
        while (!ts_node_is_null(scope)) {
            if (type_in(scope, kScopeTypes)) {
                hit.scope = scope_name_of(scope, *text);
                break;
            }
            scope = ts_node_parent(scope);
        }
        out.push_back(std::move(hit));
    });
    return out;
}

std::vector<OutlineEntry> AstEngine::outline(const std::filesystem::path& path) {
    std::vector<OutlineEntry> out;
    const Snapshot snap = snapshot(path);
    if (!snap) return out;
    collect_outline(snap.root(), *snap.text, out);
    return out;
}

std::vector<CallSite> AstEngine::call_sites(const std::filesystem::path& path) {
    std::vector<CallSite> out;
    const Snapshot snap = snapshot(path);
    if (!snap) return out;
    const std::string* text = snap.text;

    walk_named(snap.root(), [&](TSNode n) {
        if (!type_in(n, {"call_expression", "call"})) return;
        CallSite site;
        site.callee = callee_name(n, *text);
        if (site.callee.empty() || site.callee == "require" || site.callee == "import") return;
        site.line = line_1based(n);
        TSNode scope = ts_node_parent(n);
        while (!ts_node_is_null(scope)) {
            if (type_in(scope, kScopeTypes)) {
                site.caller = scope_name_of(scope, *text);
                break;
            }
            scope = ts_node_parent(scope);
        }
        out.push_back(std::move(site));
    });
    return out;
}

std::vector<FunctionInfo> AstEngine::functions(const std::filesystem::path& path) {
    std::vector<FunctionInfo> out;
    const Snapshot snap = snapshot(path);
    if (!snap) return out;
    const std::string& source = *snap.text;
    walk_named(snap.root(), [&](TSNode n) {
        const std::string_view t = node_type(n);
        if (type_in(n, {"lexical_declaration", "variable_declaration"})) {
            if (is_export_wrapped(n)) {
                for (TSNode child = ts_node_named_child(n, 0); !ts_node_is_null(child);
                     child = ts_node_next_named_sibling(child)) {
                    TSNode name = find_declared_name(child);
                    TSNode value = child_by_name(child, "value");
                    if (ts_node_is_null(name) || type_in(value, {"arrow_function", "function_expression", "function"})) continue;
                    FunctionInfo info;
                    info.name = node_text(name, source);
                    info.kind = "symbol";
                    info.exported = true;
                    info.start_line = line_1based(child);
                    info.end_line = end_line_inclusive(child);
                    out.push_back(std::move(info));
                }
            }
        }
        if (type_in(n, {"type_alias_declaration", "type_item", "alias_declaration"})) {
            TSNode name = find_declared_name(n);
            if (!ts_node_is_null(name)) {
                FunctionInfo info;
                info.name = node_text(name, source);
                info.kind = "symbol";
                info.exported = is_effectively_exported(n, t);
                info.start_line = line_1based(n);
                info.end_line = end_line_inclusive(n);
                out.push_back(std::move(info));
            }
        }
        const bool is_class = type_in(n, kClassTypes);
        if (!is_class && !type_in(n, kFunctionTypes)) return;
        TSNode name{};
        TSNode definition = n;
        if (type_in(n, {"arrow_function", "function_expression", "function"})) {
            TSNode parent = ts_node_parent(n);
            if (!ts_node_is_null(parent) && type_in(parent, {"variable_declarator", "pair", "assignment_expression"})) {
                name = find_declared_name(parent);
                definition = parent;
            }
        }
        if (ts_node_is_null(name)) name = find_declared_name(n);
        if (ts_node_is_null(name)) return;
        FunctionInfo info;
        info.name = node_text(name, source);
        info.kind = is_class ? "class" : (t == "method_definition" || t == "method_declaration" ? "method" : "function");
        info.exported = is_effectively_exported(definition, node_type(definition));
        info.start_line = line_1based(definition);
        info.end_line = end_line_inclusive(definition);
        out.push_back(std::move(info));
    });
    return out;
}

std::vector<FunctionInfo> AstEngine::functions(const std::filesystem::path& path, std::string_view source) {
    std::vector<FunctionInfo> out;
    std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(parse_source(path, source), &ts_tree_delete);
    if (!tree) return out;
    walk_named(ts_tree_root_node(tree.get()), [&](TSNode n) {
        const std::string_view t = node_type(n);
        if (type_in(n, {"lexical_declaration", "variable_declaration"})) {
            if (is_export_wrapped(n)) {
                for (TSNode child = ts_node_named_child(n, 0); !ts_node_is_null(child);
                     child = ts_node_next_named_sibling(child)) {
                    TSNode name = find_declared_name(child);
                    TSNode value = child_by_name(child, "value");
                    if (ts_node_is_null(name) || type_in(value, {"arrow_function", "function_expression", "function"})) continue;
                    FunctionInfo info;
                    info.name = std::string(source.substr(ts_node_start_byte(name), ts_node_end_byte(name) - ts_node_start_byte(name)));
                    info.kind = "symbol";
                    info.exported = true;
                    info.start_line = line_1based(child);
                    info.end_line = end_line_inclusive(child);
                    out.push_back(std::move(info));
                }
            }
        }
        if (type_in(n, {"type_alias_declaration", "type_item", "alias_declaration"})) {
            TSNode name = find_declared_name(n);
            if (!ts_node_is_null(name)) {
                FunctionInfo info;
                info.name = std::string(source.substr(ts_node_start_byte(name), ts_node_end_byte(name) - ts_node_start_byte(name)));
                info.kind = "symbol";
                info.exported = is_effectively_exported(n, t);
                info.start_line = line_1based(n);
                info.end_line = end_line_inclusive(n);
                out.push_back(std::move(info));
            }
        }
        const bool is_class = type_in(n, kClassTypes);
        if (!is_class && !type_in(n, kFunctionTypes)) return;
        TSNode name{};
        TSNode definition = n;
        if (type_in(n, {"arrow_function", "function_expression", "function"})) {
            TSNode parent = ts_node_parent(n);
            if (!ts_node_is_null(parent) && type_in(parent, {"variable_declarator", "pair", "assignment_expression"})) {
                name = find_declared_name(parent);
                definition = parent;
            }
        }
        if (ts_node_is_null(name)) name = find_declared_name(n);
        if (ts_node_is_null(name)) return;
        FunctionInfo info;
        info.name = std::string(source.substr(ts_node_start_byte(name), ts_node_end_byte(name) - ts_node_start_byte(name)));
        info.kind = is_class ? "class" : (t == "method_definition" || t == "method_declaration" ? "method" : "function");
        info.exported = is_effectively_exported(definition, node_type(definition));
        info.start_line = line_1based(definition);
        info.end_line = end_line_inclusive(definition);
        out.push_back(std::move(info));
    });
    return out;
}

std::vector<AstNodeRange> AstEngine::node_ranges(const std::filesystem::path& path,
                                                 std::initializer_list<std::string_view> types) {
    std::vector<AstNodeRange> out;
    const Snapshot snap = snapshot(path);
    if (!snap) return out;
    walk_with_decision_depth(snap.root(), types, [&](TSNode n, std::size_t depth) {
        if (!type_in(n, types)) return;
        AstNodeRange range;
        range.type = std::string(node_type(n));
        range.start_byte = ts_node_start_byte(n);
        range.end_byte = ts_node_end_byte(n);
        range.start_line = line_1based(n);
        range.end_line = end_line_inclusive(n);
        range.nesting_depth = depth;
        if (range.type == "binary_expression") range.op_text = logical_operator_token(n);
        out.push_back(std::move(range));
    });
    return out;
}

std::vector<AstNodeRange> AstEngine::node_ranges(const std::filesystem::path& path, std::string_view source,
                                                 std::initializer_list<std::string_view> types) {
    std::vector<AstNodeRange> out;
    std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(parse_source(path, source), &ts_tree_delete);
    if (!tree) return out;
    walk_with_decision_depth(ts_tree_root_node(tree.get()), types, [&](TSNode n, std::size_t depth) {
        if (!type_in(n, types)) return;
        AstNodeRange range;
        range.type = std::string(node_type(n));
        range.start_byte = ts_node_start_byte(n);
        range.end_byte = ts_node_end_byte(n);
        range.start_line = line_1based(n);
        range.end_line = end_line_inclusive(n);
        range.nesting_depth = depth;
        if (range.type == "binary_expression") range.op_text = logical_operator_token(n);
        out.push_back(std::move(range));
    });
    return out;
}

namespace {

std::string enclosing_scope_in(const AstEngine::Snapshot& snap, std::size_t line_1based) {
    if (!snap) return {};
    TSPoint point{static_cast<std::uint32_t>(line_1based == 0 ? 0 : line_1based - 1), 0};
    TSNode node = ts_node_descendant_for_point_range(snap.root(), point, point);
    if (ts_node_is_null(node)) return {};
    while (!ts_node_is_null(node)) {
        if (type_in(node, kScopeTypes)) {
            return scope_name_of(node, *snap.text);
        }
        node = ts_node_parent(node);
    }
    return {};
}

}  // namespace

std::string AstEngine::enclosing_scope(const std::filesystem::path& path, std::size_t line_1based) {
    return enclosing_scope_in(snapshot(path), line_1based);
}

std::string AstEngine::enclosing_scope(const std::filesystem::path& path, std::string_view source,
                                       std::size_t line_1based) {
    return enclosing_scope_in(snapshot(path, source), line_1based);
}

std::vector<std::string> AstEngine::import_specifiers(const std::filesystem::path& path) {
    std::vector<std::string> out;
    const Snapshot snap = snapshot(path);
    if (!snap) return out;
    const std::string* text = snap.text;

    walk_named(snap.root(), [&](TSNode n) {
        const std::string_view t = node_type(n);
        if (t == "import_statement" || t == "import_from_statement" || t == "import_declaration") {
            TSNode src = child_by_name(n, "source");
            if (ts_node_is_null(src)) src = child_by_name(n, "path");
            if (ts_node_is_null(src)) src = child_by_name(n, "module_name");
            if (!ts_node_is_null(src)) {
                out.push_back(strip_quotes(node_text(src, *text)));
            }
        } else if (t == "call_expression") {
            TSNode fn = child_by_name(n, "function");
            if (!ts_node_is_null(fn) && node_text(fn, *text) == "require") {
                TSNode args = child_by_name(n, "arguments");
                if (!ts_node_is_null(args)) {
                    TSNode first = ts_node_named_child(args, 0);
                    if (!ts_node_is_null(first)) {
                        out.push_back(strip_quotes(node_text(first, *text)));
                    }
                }
            }
        } else if (t == "preproc_include") {
            TSNode first = ts_node_named_child(n, 0);
            if (!ts_node_is_null(first)) {
                out.push_back(strip_quotes(node_text(first, *text)));
            }
        } else if (t == "use_declaration" || t == "use_list" || t == "use_wildcard_declaration") {
            TSNode src = child_by_name(n, "argument");
            if (!ts_node_is_null(src)) out.push_back(strip_quotes(node_text(src, *text)));
        }
    });
    return out;
}

}  // namespace vibezoo::ast
