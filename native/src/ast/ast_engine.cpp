#include "ast/ast_engine.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <functional>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <vector>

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

constexpr std::size_t kMaxCacheEntries = 256;
constexpr std::size_t kMaxCacheBytes = 64 * 1024 * 1024;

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
    if (t.empty()) return false;
    for (const std::string_view s : types) {
        if (t == s) return true;
    }
    return false;
}

bool is_identifier_type(std::string_view t) {
    return t == "identifier" || t == "property_identifier" ||
           t == "shorthand_property_identifier" || t == "shorthand_property_identifier_pattern" ||
           t == "type_identifier" || t == "field_identifier" || t == "package_identifier" ||
           t == "namespace_identifier" || t == "destructor_name";
}

constexpr std::initializer_list<std::string_view> kFunctionTypes = {
    "function_declaration",         "function_definition",
    "function_item",                "method_definition",
    "method_declaration",           "arrow_function",
    "function_expression",          "function",
    "generator_function",           "generator_function_declaration",
    "function_signature",           "lambda",
    "lambda_expression",
};

constexpr std::initializer_list<std::string_view> kScopeTypes = {
    "function_declaration",  "function_definition", "function_item",     "method_definition",
    "method_declaration",    "method_invocation",   "arrow_function",    "function_expression",
    "function",              "generator_function",  "generator_function_declaration",
    "class_declaration",     "abstract_class_declaration",               "class_definition",
    "class_specifier",       "interface_declaration",                     "trait_item",
    "impl_item",             "namespace_definition",                      "module",
    "lexical_declaration",
};

constexpr std::initializer_list<std::string_view> kClassTypes = {
    "class_declaration", "abstract_class_declaration", "class_definition", "class_specifier",
    "struct_specifier",  "interface_declaration",      "trait_item",       "struct_item",
    "enum_item",         "impl_item",
};

// Containers whose direct function members are methods (class/struct/trait/impl).
constexpr std::initializer_list<std::string_view> kMethodContainerTypes = {
    "class_declaration",          "abstract_class_declaration", "class_definition",
    "class_specifier",            "struct_specifier",          "interface_declaration",
    "trait_item",                 "impl_item",
};

// Structural nesting nodes that raise nesting depth by one. Decision-only
// nodes (elif_clause, switch_case, case_statement, expression_case, type_case,
// communication_case, match_arm, conditional/ternary, boolean_operator and
// logical binary_expression) are intentionally excluded: they add cyclomatic
// complexity but never nesting depth.
constexpr std::initializer_list<std::string_view> kNestingNodeTypes = {
    "if_statement",    "if_expression",   "for_statement", "for_in_statement",
    "for_range_loop",  "for_expression",  "while_statement", "while_expression",
    "loop_expression", "do_statement",    "switch_statement", "match_expression",
    "try_statement",   "catch_clause",    "except_clause",
};

bool is_nesting_node(std::string_view t) {
    if (t.empty()) return false;
    for (const std::string_view s : kNestingNodeTypes) {
        if (t == s) return true;
    }
    return false;
}

constexpr std::initializer_list<std::string_view> kDefinitionNodeTypes = {
    "function_declaration", "class_declaration", "abstract_class_declaration",
    "interface_declaration", "method_definition", "method_declaration",
    "type_alias_declaration", "enum_declaration", "internal_module", "namespace_definition",
    "function_item", "struct_item", "enum_item", "trait_item", "impl_item", "type_item",
    "function_definition", "class_definition", "class_specifier", "struct_specifier",
    "enum_specifier", "type_definition", "alias_declaration", "type_spec", "type_alias",
    "field_declaration", "public_field_definition", "field_definition",
    "variable_declarator", "lexical_declaration",
};

constexpr std::size_t kMaxTraversalDepth = 4096;

struct WalkFrame {
    TSNode node;
    std::size_t depth;
};

std::vector<TSNode> named_children(TSNode node) {
    std::vector<TSNode> children;
    if (ts_node_is_null(node)) return children;
    const std::uint32_t count = ts_node_named_child_count(node);
    children.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (!ts_node_is_null(child)) children.push_back(child);
    }
    return children;
}

void walk_named(TSNode node, const std::function<void(TSNode)>& fn) {
    std::vector<WalkFrame> stack;
    if (!ts_node_is_null(node)) stack.push_back({node, 0});
    while (!stack.empty()) {
        const WalkFrame frame = stack.back();
        stack.pop_back();
        fn(frame.node);
        if (frame.depth >= kMaxTraversalDepth) continue;
        const auto children = named_children(frame.node);
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            stack.push_back({*it, frame.depth + 1});
        }
    }
}

void walk_with_decision_depth(TSNode node, const std::function<void(TSNode, std::size_t)>& fn) {
    struct DecisionFrame {
        TSNode node;
        std::size_t depth;
        std::size_t decision_depth;
    };
    std::vector<DecisionFrame> stack;
    if (!ts_node_is_null(node)) stack.push_back({node, 0, 0});
    while (!stack.empty()) {
        const DecisionFrame frame = stack.back();
        stack.pop_back();
        std::size_t child_decision = frame.decision_depth;
        if (is_nesting_node(node_type(frame.node))) ++child_decision;
        fn(frame.node, child_decision);
        if (type_in(frame.node, kFunctionTypes)) child_decision = 0;
        if (frame.depth >= kMaxTraversalDepth) continue;
        const auto children = named_children(frame.node);
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            stack.push_back({*it, frame.depth + 1, child_decision});
        }
    }
}

TSNode child_by_name(TSNode node, std::string_view name) {
    if (ts_node_is_null(node)) return {};
    return ts_node_child_by_field_name(node, name.data(), static_cast<std::uint32_t>(name.size()));
}

TSNode find_declarator_name(TSNode node, std::size_t depth = 0) {
    if (ts_node_is_null(node) || depth >= 64) return {};
    const std::string_view t = node_type(node);
    if (t == "qualified_identifier") {
        TSNode name = child_by_name(node, "name");
        if (!ts_node_is_null(name)) {
            TSNode found = find_declarator_name(name, depth + 1);
            if (!ts_node_is_null(found)) return found;
        }
    }
    if (is_identifier_type(t)) return node;
    if (TSNode name = child_by_name(node, "name"); !ts_node_is_null(name) &&
        is_identifier_type(node_type(name))) {
        return name;
    }
    if (TSNode declarator = child_by_name(node, "declarator"); !ts_node_is_null(declarator)) {
        return find_declarator_name(declarator, depth + 1);
    }
    const std::uint32_t count = ts_node_named_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (type_in(child, {"function_declarator", "pointer_declarator", "reference_declarator",
                            "parenthesized_declarator", "qualified_identifier", "template_function",
                            "struct_declarator", "array_declarator"})) {
            if (TSNode name = find_declarator_name(child, depth + 1); !ts_node_is_null(name)) return name;
        }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (is_identifier_type(node_type(child))) return child;
    }
    return {};
}

TSNode find_declared_name(TSNode node, std::size_t depth = 0) {
    if (ts_node_is_null(node) || depth >= 64) return {};
    if (node_type(node) == "impl_item") {
        TSNode type = child_by_name(node, "type");
        return ts_node_is_null(type) ? TSNode{} : find_declared_name(type, depth + 1);
    }
    if (is_identifier_type(node_type(node))) return node;
    if (TSNode name = child_by_name(node, "name"); !ts_node_is_null(name) &&
        is_identifier_type(node_type(name))) {
        return name;
    }
    if (TSNode declarator = child_by_name(node, "declarator"); !ts_node_is_null(declarator)) {
        return find_declarator_name(declarator, depth + 1);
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
            if (TSNode name = find_declarator_name(child, depth + 1); !ts_node_is_null(name)) return name;
        }
        if (type_in(child, {"template_declaration", "decorated_definition"})) {
            if (TSNode name = find_declared_name(child, depth + 1); !ts_node_is_null(name)) return name;
        }
    }
    return {};
}

std::string node_text(TSNode node, std::string_view source) {
    if (ts_node_is_null(node)) return {};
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
    if (ts_node_is_null(node)) return 0;
    return static_cast<std::size_t>(ts_node_start_point(node).row) + 1;
}

std::size_t end_line_inclusive(TSNode node) {
    if (ts_node_is_null(node)) return 0;
    const TSPoint end = ts_node_end_point(node);
    std::size_t row = static_cast<std::size_t>(end.row);
    if (end.column > 0) ++row;
    return row == 0 ? 1 : row;
}

// Identifier node that names an owner context holding an anonymous function
// expression (arrow_function / function_expression / function).
TSNode named_owner_node(TSNode owner) {
    if (ts_node_is_null(owner)) return {};
    const std::string_view t = node_type(owner);
    if (t == "variable_declarator") {
        TSNode name = child_by_name(owner, "name");
        if (is_identifier_type(node_type(name))) return name;
        return find_declarator_name(name);
    }
    if (t == "public_field_definition" || t == "field_definition") {
        TSNode name = child_by_name(owner, "name");
        if (ts_node_is_null(name)) name = child_by_name(owner, "property");
        if (is_identifier_type(node_type(name))) return name;
        return {};
    }
    if (t == "pair") {
        TSNode key = child_by_name(owner, "key");
        if (is_identifier_type(node_type(key))) return key;
        return {};
    }
    if (t == "assignment_expression") {
        TSNode left = child_by_name(owner, "left");
        if (is_identifier_type(node_type(left))) return left;
        if (node_type(left) == "member_expression") {
            TSNode prop = child_by_name(left, "property");
            if (is_identifier_type(node_type(prop))) return prop;
        }
        return {};
    }
    return {};
}

std::string scope_name_of(TSNode scope, std::string_view source) {
    if (ts_node_is_null(scope)) return {};
    const std::string_view t = node_type(scope);
    if (t == "module") return {};
    if (type_in(scope, {"lexical_declaration", "variable_declaration"})) {
        for (TSNode n = ts_node_named_child(scope, 0); !ts_node_is_null(n);
             n = ts_node_next_named_sibling(n)) {
            if (type_in(n, {"variable_declarator", "variable_declaration"})) {
                TSNode name = find_declared_name(n);
                if (!ts_node_is_null(name)) return node_text(name, source);
            }
        }
    }
    if (t == "arrow_function" || t == "function_expression" || t == "function") {
        TSNode parent = ts_node_parent(scope);
        if (!ts_node_is_null(parent) &&
            type_in(parent, {"variable_declarator", "public_field_definition", "field_definition",
                             "pair", "assignment_expression"})) {
            TSNode owner = named_owner_node(parent);
            if (!ts_node_is_null(owner)) return node_text(owner, source);
        }
        return {};
    }
    if (TSNode name = find_declared_name(scope); !ts_node_is_null(name)) {
        return node_text(name, source);
    }
    return {};
}

bool is_export_wrapped(TSNode node) {
    if (ts_node_is_null(node)) return false;
    for (TSNode parent = ts_node_parent(node); !ts_node_is_null(parent);
         parent = ts_node_parent(parent)) {
        if (type_in(parent, {"export_statement", "export_declaration"})) return true;
        if (!type_in(parent, {"variable_declarator", "lexical_declaration", "variable_declaration"})) break;
    }
    return false;
}

bool has_static_storage_class(TSNode node) {
    if (ts_node_is_null(node)) return false;
    const TSNode body = child_by_name(node, "body");
    const std::uint32_t body_start =
        ts_node_is_null(body) ? std::numeric_limits<std::uint32_t>::max()
                              : ts_node_start_byte(body);
    bool is_static = false;
    std::vector<TSNode> stack;
    stack.push_back(node);
    while (!stack.empty() && !is_static) {
        const TSNode cur = stack.back();
        stack.pop_back();
        if (ts_node_start_byte(cur) >= body_start) continue;
        if (node_type(cur) == "storage_class_specifier") {
            const std::uint32_t children = ts_node_child_count(cur);
            for (std::uint32_t i = 0; i < children; ++i) {
                if (node_type(ts_node_child(cur, i)) == "static") is_static = true;
            }
            continue;
        }
        if (type_in(cur, {"compound_statement", "block"})) continue;
        const std::uint32_t count = ts_node_named_child_count(cur);
        for (std::uint32_t i = 0; i < count; ++i) stack.push_back(ts_node_named_child(cur, i));
    }
    return is_static;
}

bool is_top_level_cpp(TSNode node) {
    TSNode parent = ts_node_parent(node);
    if (ts_node_is_null(parent)) return false;
    std::string_view pt = node_type(parent);
    if (pt == "template_declaration" || pt == "linkage_specification") {
        parent = ts_node_parent(parent);
        if (ts_node_is_null(parent)) return false;
        pt = node_type(parent);
    }
    if (pt == "translation_unit") return true;
    if (pt == "namespace_definition") return !ts_node_is_null(child_by_name(parent, "name"));
    return false;
}

bool is_effectively_exported(Grammar g, TSNode node, std::string_view name) {
    if (ts_node_is_null(node)) return false;
    switch (g) {
        case Grammar::kGo: {
            bool top_level = false;
            const TSNode parent = ts_node_parent(node);
            if (!ts_node_is_null(parent)) {
                const std::string_view pt = node_type(parent);
                if (pt == "source_file") {
                    top_level = true;
                } else if (pt == "type_declaration") {
                    const TSNode grandparent = ts_node_parent(parent);
                    top_level = !ts_node_is_null(grandparent) &&
                                node_type(grandparent) == "source_file";
                }
            }
            if (!top_level || name.empty()) return false;
            return name.front() >= 'A' && name.front() <= 'Z';
        }
        case Grammar::kRust: {
            const std::uint32_t count = ts_node_child_count(node);
            for (std::uint32_t i = 0; i < count; ++i) {
                if (node_type(ts_node_child(node, i)) == "visibility_modifier") return true;
            }
            return false;
        }
        case Grammar::kPython: {
            if (name.empty() || name.front() == '_') return false;
            const TSNode parent = ts_node_parent(node);
            if (ts_node_is_null(parent)) return false;
            const std::string_view pt = node_type(parent);
            if (pt == "module") return true;
            if (pt == "decorated_definition") {
                const TSNode grandparent = ts_node_parent(parent);
                return !ts_node_is_null(grandparent) && node_type(grandparent) == "module";
            }
            return false;
        }
        case Grammar::kTypescript:
        case Grammar::kTsx:
        case Grammar::kJavascript:
            return is_export_wrapped(node);
        case Grammar::kCpp:
            return is_top_level_cpp(node) && !has_static_storage_class(node);
        case Grammar::kNone:
        case Grammar::kCount:
            break;
    }
    return false;
}

// Start node of the declaration's body (block/compound_statement, or the
// expression body of an arrow/function value). Used to cut signatures without
// being fooled by inline object types like `(opts: { a: number }) => ...`.
TSNode declaration_body_node(TSNode node) {
    if (ts_node_is_null(node)) return {};
    TSNode body = child_by_name(node, "body");
    if (!ts_node_is_null(body)) return body;
    const std::string_view t = node_type(node);
    if (t == "lexical_declaration" || t == "variable_declaration") {
        for (TSNode child = ts_node_named_child(node, 0); !ts_node_is_null(child);
             child = ts_node_next_named_sibling(child)) {
            if (!type_in(child, {"variable_declarator"})) continue;
            TSNode found = declaration_body_node(child);
            if (!ts_node_is_null(found)) return found;
        }
        return {};
    }
    if (type_in(node, {"variable_declarator", "public_field_definition", "field_definition",
                       "pair", "assignment_expression"})) {
        TSNode value = child_by_name(node, "value");
        if (ts_node_is_null(value)) value = child_by_name(node, "right");
        if (!ts_node_is_null(value) &&
            type_in(value, {"arrow_function", "function_expression", "function", "lambda"})) {
            TSNode value_body = child_by_name(value, "body");
            if (!ts_node_is_null(value_body)) return value_body;
        }
    }
    return {};
}

std::string signature_of(TSNode node, std::string_view source) {
    if (ts_node_is_null(node)) return {};
    TSNode target = node;
    const TSNode parent = ts_node_parent(node);
    if (!ts_node_is_null(parent) && type_in(parent, {"export_statement", "export_declaration"})) {
        target = parent;
    }
    const std::uint32_t start = ts_node_start_byte(target);
    if (start > source.size()) return {};
    std::size_t end = source.size();
    TSNode body = declaration_body_node(node);
    if (ts_node_is_null(body) && target.id != node.id) {
        for (TSNode child = ts_node_named_child(target, 0); !ts_node_is_null(child);
             child = ts_node_next_named_sibling(child)) {
            body = declaration_body_node(child);
            if (!ts_node_is_null(body)) break;
        }
    }
    if (!ts_node_is_null(body)) {
        end = ts_node_start_byte(body);
    } else {
        const auto brace = source.find('{', start);
        const auto newline = source.find('\n', start);
        if (newline != std::string_view::npos) end = std::min<std::size_t>(end, newline);
        if (brace != std::string_view::npos && brace < end) end = brace;
    }
    if (end > source.size()) end = source.size();
    if (end < start) end = start;
    while (end > start && (source[end - 1] == ' ' || source[end - 1] == '\t' ||
                           source[end - 1] == '\r' || source[end - 1] == '\n')) --end;
    return std::string(source.substr(start, end - start));
}

std::string outline_kind(TSNode node) {
    const std::string_view t = node_type(node);
    if (t == "class_declaration" || t == "abstract_class_declaration" || t == "class_definition" ||
        t == "class_specifier") {
        return "class";
    }
    if (t == "interface_declaration") return "interface";
    if (t == "struct_item" || t == "struct_specifier") return "struct";
    if (t == "type_spec") {
        const std::string_view tt = node_type(child_by_name(node, "type"));
        if (tt == "struct_type") return "struct";
        if (tt == "interface_type") return "interface";
        return "type";
    }
    if (t == "enum_item" || t == "enum_declaration" || t == "enum_specifier") return "enum";
    if (t == "trait_item") return "trait";
    if (t == "impl_item") return "impl";
    if (t == "method_definition" || t == "method_declaration") return "method";
    if (t == "type_alias_declaration" || t == "type_item" || t == "alias_declaration" ||
        t == "type_definition" || t == "type_alias") {
        return "type";
    }
    if (t == "namespace_definition" || t == "module" || t == "internal_module") return "namespace";
    return "function";
}

void collect_outline(TSNode root, std::string_view source, Grammar grammar,
                     const std::string& root_scope, bool root_in_type,
                     std::vector<OutlineEntry>& out) {
    struct OutlineFrame {
        TSNode node;
        std::size_t depth;
        std::string parent_scope;
        bool in_type_scope;
    };
    std::vector<OutlineFrame> stack;
    if (ts_node_is_null(root)) return;
    stack.push_back({root, 0, root_scope, root_in_type});
    while (!stack.empty()) {
        const OutlineFrame frame = stack.back();
        stack.pop_back();
        const TSNode node = frame.node;
        std::string scope_for_children = frame.parent_scope;
        bool child_in_type = frame.in_type_scope;
        const bool descend = [&]() -> bool {
    const std::string_view t = node_type(node);
    const auto qualify = [&](const std::string& raw) {
        return frame.parent_scope.empty() ? raw : frame.parent_scope + "::" + raw;
    };

    if (type_in(node, {"lexical_declaration", "variable_declaration"})) {
        const std::uint32_t declarators = ts_node_named_child_count(node);
        for (TSNode child = ts_node_named_child(node, 0); !ts_node_is_null(child);
             child = ts_node_next_named_sibling(child)) {
            TSNode name = find_declared_name(child);
            TSNode value = child_by_name(child, "value");
            if (ts_node_is_null(name) ||
                !type_in(value, {"arrow_function", "function_expression", "function"})) {
                continue;
            }
            const std::string raw = node_text(name, source);
            OutlineEntry entry;
            entry.name = qualify(raw);
            entry.kind = "function";
            entry.exported = is_effectively_exported(grammar, node, raw);
            entry.start_line = line_1based(node);
            entry.end_line = end_line_inclusive(value);
            entry.signature = signature_of(declarators == 1 ? node : child, source);
            out.push_back(std::move(entry));
        }
        return false;
    }

    if (type_in(node, {"public_field_definition", "field_definition"})) {
        TSNode name = child_by_name(node, "name");
        if (ts_node_is_null(name)) name = child_by_name(node, "property");
        const TSNode value = child_by_name(node, "value");
        if (is_identifier_type(node_type(name)) &&
            type_in(value, {"arrow_function", "function_expression", "function"})) {
            const std::string raw = node_text(name, source);
            OutlineEntry entry;
            entry.name = qualify(raw);
            entry.kind = frame.in_type_scope ? "method" : "function";
            entry.exported = is_effectively_exported(grammar, node, raw);
            entry.start_line = line_1based(node);
            entry.end_line = end_line_inclusive(value);
            entry.signature = signature_of(node, source);
            out.push_back(std::move(entry));
            return false;
        }
    }

    const bool anonymous_fn = type_in(node, {"arrow_function", "function_expression", "function"});
    const bool is_container =
        type_in(node, {"class_declaration", "abstract_class_declaration", "class_definition",
                       "class_specifier", "struct_specifier", "interface_declaration", "trait_item",
                       "impl_item", "namespace_definition", "internal_module", "module"});
    const bool emit_entry =
        type_in(node, kFunctionTypes) || type_in(node, kClassTypes) ||
        type_in(node, {"type_alias_declaration", "type_item", "alias_declaration",
                       "namespace_definition", "enum_declaration", "enum_item", "enum_specifier",
                       "type_definition", "type_spec", "type_alias", "internal_module"});

    if (emit_entry) {
        TSNode name{};
        if (anonymous_fn) {
            const TSNode owner = ts_node_parent(node);
            if (!ts_node_is_null(owner) &&
                type_in(owner, {"variable_declarator", "public_field_definition",
                                "field_definition"})) {
                name = named_owner_node(owner);
            }
            if (ts_node_is_null(name) && type_in(node, {"function_expression", "function"})) {
                const TSNode own = child_by_name(node, "name");
                if (is_identifier_type(node_type(own))) name = own;
            }
            if (ts_node_is_null(name)) return false;
        } else {
            name = find_declared_name(node);
        }
        std::string display_name;
        if (!ts_node_is_null(name)) {
            std::string raw = node_text(name, source);
            const std::size_t dot = raw.rfind('.');
            if (dot != std::string::npos && dot + 1 < raw.size()) raw = raw.substr(dot + 1);
            display_name = qualify(raw);
            OutlineEntry e;
            e.name = display_name;
            e.kind = outline_kind(node);
            if (e.kind == "function" && frame.in_type_scope) e.kind = "method";
            e.exported = is_effectively_exported(grammar, node, raw);
            e.start_line = line_1based(node);
            e.end_line = end_line_inclusive(node);
            e.signature = signature_of(node, source);
            out.push_back(std::move(e));
        }
        if (is_container) {
            if (!ts_node_is_null(name)) scope_for_children = display_name;
            child_in_type = type_in(node, kMethodContainerTypes);
        } else {
            // Only Python function bodies are descended to surface nested
            // functions; other function bodies carry no outline entries.
            if (t != "function_definition" || node_type(child_by_name(node, "body")) != "block") return false;
            child_in_type = false;
        }
    } else if (is_container) {
        child_in_type = type_in(node, kMethodContainerTypes);
    }
    return true;
        }();
        if (!descend || frame.depth >= kMaxTraversalDepth) continue;
        const auto children = named_children(node);
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            stack.push_back({*it, frame.depth + 1, scope_for_children, child_in_type});
        }
    }
}

std::string function_kind_of(TSNode node, std::string_view t) {
    if (t == "method_definition" || t == "method_declaration") return "method";
    for (TSNode ancestor = ts_node_parent(node); !ts_node_is_null(ancestor);
         ancestor = ts_node_parent(ancestor)) {
        if (type_in(ancestor, kMethodContainerTypes)) return "method";
        if (type_in(ancestor, kFunctionTypes)) break;
    }
    return "function";
}

// The direct logical operator token of a binary_expression node ("&&" / "||" /
// "??"), or empty for any other operator. Nested binary_expressions are
// separate nodes, so counting each node's own token never double-counts.
std::string logical_operator_token(TSNode node) {
    if (ts_node_is_null(node)) return {};
    const std::uint32_t count = ts_node_child_count(node);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_child(node, i);
        if (ts_node_is_named(child)) continue;
        const std::string_view t = node_type(child);
        if (t == "&&" || t == "||" || t == "??") return std::string(t);
    }
    return {};
}

// Unwraps call callees down to the terminal identifier for any of the seven
// grammars: generic_function/template_function/member_expression/attribute/
// selector_expression/field_expression/scoped_identifier/qualified_identifier.
TSNode terminal_callee_node(TSNode fn) {
    for (int guard = 0; guard < 32 && !ts_node_is_null(fn); ++guard) {
        const std::string_view t = node_type(fn);
        TSNode next{};
        if (t == "generic_function") {
            next = child_by_name(fn, "function");
        } else if (t == "template_function") {
            next = child_by_name(fn, "name");
        } else if (t == "member_expression") {
            next = child_by_name(fn, "property");
        } else if (t == "attribute") {
            next = child_by_name(fn, "attribute");
        } else if (t == "selector_expression" || t == "field_expression") {
            next = child_by_name(fn, "field");
        } else if (t == "scoped_identifier" || t == "qualified_identifier") {
            next = child_by_name(fn, "name");
        } else {
            break;
        }
        if (ts_node_is_null(next)) break;
        fn = next;
    }
    return fn;
}

std::string callee_name(TSNode call, std::string_view source) {
    if (ts_node_is_null(call)) return {};
    TSNode fn = child_by_name(call, "function");
    if (ts_node_is_null(fn)) fn = child_by_name(call, "name");
    if (ts_node_is_null(fn)) return {};
    const TSNode terminal = terminal_callee_node(fn);
    if (ts_node_is_null(terminal)) return {};
    return node_text(terminal, source);
}

Grammar grammar_of_path(const std::filesystem::path& path) {
    std::string ext = platform::path_to_utf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return grammar_for_extension(ext);
}

std::vector<AstNodeRange> collect_node_ranges(const AstEngine::Snapshot& snap,
                                              std::initializer_list<std::string_view> types) {
    std::vector<AstNodeRange> out;
    if (!snap) return out;
    walk_with_decision_depth(snap.root(), [&](TSNode n, std::size_t depth) {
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

void collect_functions(TSNode root, const std::string& source, Grammar grammar,
                       std::vector<FunctionInfo>& out) {
    walk_named(root, [&](TSNode n) {
        if (ts_node_is_null(n)) return;
        const std::string_view t = node_type(n);
        if (type_in(n, {"lexical_declaration", "variable_declaration"})) {
            if (is_export_wrapped(n)) {
                for (TSNode child = ts_node_named_child(n, 0); !ts_node_is_null(child);
                     child = ts_node_next_named_sibling(child)) {
                    TSNode name = find_declared_name(child);
                    const TSNode value = child_by_name(child, "value");
                    if (ts_node_is_null(name) ||
                        type_in(value, {"arrow_function", "function_expression", "function"})) {
                        continue;
                    }
                    const std::string name_text = node_text(name, source);
                    FunctionInfo info;
                    info.name = name_text;
                    info.kind = "symbol";
                    info.exported = is_effectively_exported(grammar, n, name_text);
                    info.start_line = line_1based(child);
                    info.end_line = end_line_inclusive(child);
                    out.push_back(std::move(info));
                }
            }
        }
        if (type_in(n, {"type_alias_declaration", "type_item", "alias_declaration", "type_spec",
                        "type_alias", "type_definition"})) {
            TSNode name = find_declared_name(n);
            if (!ts_node_is_null(name)) {
                const std::string name_text = node_text(name, source);
                FunctionInfo info;
                info.name = name_text;
                info.kind = "symbol";
                info.exported = is_effectively_exported(grammar, n, name_text);
                info.start_line = line_1based(n);
                info.end_line = end_line_inclusive(n);
                out.push_back(std::move(info));
            }
        }
        const bool is_class = type_in(n, kClassTypes);
        if (!is_class && !type_in(n, kFunctionTypes)) return;
        TSNode name{};
        TSNode definition = n;
        const bool anonymous_fn = type_in(n, {"arrow_function", "function_expression", "function"});
        if (anonymous_fn) {
            const TSNode parent = ts_node_parent(n);
            if (!ts_node_is_null(parent) &&
                type_in(parent, {"variable_declarator", "public_field_definition", "field_definition",
                                 "pair", "assignment_expression"})) {
                const TSNode owner = named_owner_node(parent);
                if (!ts_node_is_null(owner)) {
                    name = owner;
                    definition = parent;
                }
            }
            if (ts_node_is_null(name) && type_in(n, {"function_expression", "function"})) {
                const TSNode own = child_by_name(n, "name");
                if (is_identifier_type(node_type(own))) name = own;
            }
            if (ts_node_is_null(name)) return;
        }
        if (ts_node_is_null(name)) name = find_declared_name(n);
        if (ts_node_is_null(name)) return;
        const std::string name_text = node_text(name, source);
        if (name_text.empty()) return;
        FunctionInfo info;
        info.name = name_text;
        info.kind = is_class ? "class" : function_kind_of(n, t);
        info.exported = is_effectively_exported(grammar, definition, name_text);
        info.start_line = line_1based(definition);
        info.end_line = end_line_inclusive(definition);
        out.push_back(std::move(info));
    });
}

void collect_binding_identifiers(TSNode node, std::string_view source, const std::string& symbol,
                                 bool* found) {
    if (ts_node_is_null(node) || *found) return;
    if (is_identifier_type(node_type(node))) {
        if (node_text(node, source) == symbol) *found = true;
        return;
    }
    walk_named(node, [&](TSNode child) {
        if (is_identifier_type(node_type(child)) && node_text(child, source) == symbol) *found = true;
    });
}

bool function_declares_param_shadow(TSNode function, std::string_view source,
                                   const std::string& symbol) {
    if (ts_node_is_null(function)) return false;
    bool found = false;
    // Single-parameter arrow function: `sym => sym + 1` (field name `parameter`).
    TSNode single_param = child_by_name(function, "parameter");
    if (!ts_node_is_null(single_param)) {
        collect_binding_identifiers(single_param, source, symbol, &found);
        if (found) return true;
    }
    TSNode parameters = child_by_name(function, "parameters");
    if (ts_node_is_null(parameters)) parameters = child_by_name(function, "formal_parameters");
    if (!ts_node_is_null(parameters)) {
        walk_named(parameters, [&](TSNode parameter) {
            if (found || !type_in(parameter, {"identifier", "list_splat_pattern", "dictionary_splat_pattern",
                                              "typed_parameter", "typed_default_parameter",
                                              "default_parameter", "required_parameter", "optional_parameter",
                                              "parameter", "parameter_declaration",
                                              "variadic_parameter_declaration"})) {
                return;
            }
            TSNode name = child_by_name(parameter, "name");
            if (ts_node_is_null(name)) name = child_by_name(parameter, "pattern");
            if (ts_node_is_null(name)) name = find_declarator_name(parameter);
            if (ts_node_is_null(name) && is_identifier_type(node_type(parameter))) name = parameter;
            collect_binding_identifiers(name, source, symbol, &found);
        });
    }
    return found;
}

bool node_declares_binding(TSNode stmt, std::string_view source, const std::string& symbol,
                           bool hoisted_only) {
    if (ts_node_is_null(stmt)) return false;
    const std::string_view t = node_type(stmt);
    bool found = false;
    if (hoisted_only) {
        if (t == "variable_declaration") {
            const std::uint32_t count = ts_node_named_child_count(stmt);
            for (std::uint32_t i = 0; i < count && !found; ++i) {
                const TSNode decl = ts_node_named_child(stmt, i);
                if (node_type(decl) == "variable_declarator") {
                    collect_binding_identifiers(child_by_name(decl, "name"), source, symbol, &found);
                }
            }
        } else if (t == "function_declaration") {
            collect_binding_identifiers(child_by_name(stmt, "name"), source, symbol, &found);
        }
        return found;
    }
    if (t == "lexical_declaration" || t == "variable_declaration" || t == "var_declaration") {
        const std::uint32_t count = ts_node_named_child_count(stmt);
        for (std::uint32_t i = 0; i < count && !found; ++i) {
            const TSNode decl = ts_node_named_child(stmt, i);
            if (node_type(decl) == "variable_declarator") {
                collect_binding_identifiers(child_by_name(decl, "name"), source, symbol, &found);
            } else if (node_type(decl) == "var_spec") {
                collect_binding_identifiers(child_by_name(decl, "name"), source, symbol, &found);
            }
        }
        return found;
    }
    if (t == "function_declaration" || t == "class_declaration" || t == "function_definition" ||
        t == "class_definition" || t == "function_item" || t == "struct_item" || t == "enum_item") {
        collect_binding_identifiers(find_declared_name(stmt), source, symbol, &found);
        return found;
    }
    if (t == "let_declaration") {
        TSNode pat = child_by_name(stmt, "pattern");
        if (ts_node_is_null(pat)) pat = child_by_name(stmt, "name");
        collect_binding_identifiers(pat, source, symbol, &found);
        return found;
    }
    if (t == "short_var_declaration" || t == "range_clause") {
        collect_binding_identifiers(child_by_name(stmt, "left"), source, symbol, &found);
        return found;
    }
    if (t == "assignment") {
        collect_binding_identifiers(child_by_name(stmt, "left"), source, symbol, &found);
        return found;
    }
    if (t == "expression_statement") {
        const std::uint32_t count = ts_node_named_child_count(stmt);
        for (std::uint32_t i = 0; i < count && !found; ++i) {
            const TSNode child = ts_node_named_child(stmt, i);
            if (node_type(child) == "assignment") {
                collect_binding_identifiers(child_by_name(child, "left"), source, symbol, &found);
            }
        }
        return found;
    }
    if (t == "declaration" || t == "init_declarator") {
        // C/C++ local variable declaration.
        const std::uint32_t count = ts_node_named_child_count(stmt);
        if (t == "init_declarator") {
            collect_binding_identifiers(find_declarator_name(stmt), source, symbol, &found);
        } else {
            for (std::uint32_t i = 0; i < count && !found; ++i) {
                const TSNode child = ts_node_named_child(stmt, i);
                if (type_in(child, {"init_declarator", "declarator", "pointer_declarator",
                                    "reference_declarator", "array_declarator",
                                    "parenthesized_declarator"})) {
                    collect_binding_identifiers(find_declarator_name(child), source, symbol, &found);
                }
            }
            if (!found) {
                TSNode decl = child_by_name(stmt, "declarator");
                if (!ts_node_is_null(decl)) {
                    collect_binding_identifiers(find_declarator_name(decl), source, symbol, &found);
                }
            }
        }
        return found;
    }
    if (t == "export_statement") {
        const std::uint32_t count = ts_node_named_child_count(stmt);
        for (std::uint32_t i = 0; i < count && !found; ++i) {
            if (node_declares_binding(ts_node_named_child(stmt, i), source, symbol, hoisted_only)) {
                found = true;
            }
        }
    }
    return found;
}

bool function_declares_hoisted_shadow(TSNode function, std::string_view source,
                                      const std::string& symbol) {
    if (ts_node_is_null(function)) return false;
    struct BindFrame {
        TSNode node;
        std::size_t depth;
    };
    std::vector<BindFrame> stack{{function, 0}};
    while (!stack.empty()) {
        const TSNode current = stack.back().node;
        const std::size_t depth = stack.back().depth;
        stack.pop_back();
        if (current.id != function.id &&
            (type_in(current, kFunctionTypes) || type_in(current, kClassTypes))) {
            continue;
        }
        if (current.id != function.id && node_declares_binding(current, source, symbol, true)) {
            return true;
        }
        if (depth >= kMaxTraversalDepth) continue;
        const std::uint32_t count = ts_node_named_child_count(current);
        for (std::uint32_t i = 0; i < count; ++i) {
            stack.push_back({ts_node_named_child(current, i), depth + 1});
        }
    }
    return false;
}

bool block_declares_local_shadow(TSNode block, std::uint32_t before_or_at_byte,
                                 std::string_view source, const std::string& symbol) {
    if (ts_node_is_null(block)) return false;
    const std::uint32_t count = ts_node_named_child_count(block);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode stmt = ts_node_named_child(block, i);
        if (ts_node_start_byte(stmt) > before_or_at_byte) break;
        if (node_declares_binding(stmt, source, symbol, false)) return true;
    }
    return false;
}

bool catch_declares_shadow(TSNode catch_node, std::string_view source,
                           const std::string& symbol) {
    if (ts_node_is_null(catch_node)) return false;
    const std::string_view t = node_type(catch_node);
    bool found = false;
    if (t == "catch_clause") {
        TSNode param = child_by_name(catch_node, "parameter");
        if (!ts_node_is_null(param)) {
            collect_binding_identifiers(param, source, symbol, &found);
            if (found) return true;
        }
        const std::uint32_t count = ts_node_named_child_count(catch_node);
        for (std::uint32_t i = 0; i < count && !found; ++i) {
            const TSNode child = ts_node_named_child(catch_node, i);
            if (type_in(child, {"parameter_declaration", "parameter_list"})) {
                collect_binding_identifiers(find_declarator_name(child), source, symbol, &found);
            }
        }
        return found;
    }
    if (t == "except_clause") {
        const std::uint32_t count = ts_node_named_child_count(catch_node);
        for (std::uint32_t i = 0; i < count && !found; ++i) {
            const TSNode child = ts_node_named_child(catch_node, i);
            if (node_type(child) == "as_pattern") {
                TSNode alias = child_by_name(child, "alias");
                if (!ts_node_is_null(alias)) {
                    collect_binding_identifiers(alias, source, symbol, &found);
                }
            }
        }
        if (!found) {
            // Fallback for older Python grammar shapes: identifier directly after `as`.
            const std::uint32_t raw_count = ts_node_child_count(catch_node);
            bool saw_as = false;
            for (std::uint32_t i = 0; i < raw_count && !found; ++i) {
                const TSNode child = ts_node_child(catch_node, i);
                if (node_type(child) == "as") {
                    saw_as = true;
                } else if (saw_as && ts_node_is_named(child)) {
                    collect_binding_identifiers(child, source, symbol, &found);
                    break;
                }
            }
        }
    }
    return found;
}

bool for_clause_declares_shadow(TSNode for_node, std::string_view source,
                                const std::string& symbol) {
    if (ts_node_is_null(for_node)) return false;
    const std::string_view t = node_type(for_node);
    bool found = false;
    if (t == "for_in_statement") {
        TSNode left = child_by_name(for_node, "left");
        collect_binding_identifiers(left, source, symbol, &found);
        return found;
    }
    if (t == "for_statement") {
        TSNode init = child_by_name(for_node, "initializer");
        if (!ts_node_is_null(init) && node_declares_binding(init, source, symbol, false)) {
            return true;
        }
        TSNode left = child_by_name(for_node, "left");
        if (!ts_node_is_null(left)) {
            collect_binding_identifiers(left, source, symbol, &found);
            if (found) return true;
        }
        const std::uint32_t count = ts_node_named_child_count(for_node);
        for (std::uint32_t i = 0; i < count && !found; ++i) {
            const TSNode child = ts_node_named_child(for_node, i);
            if (node_type(child) == "range_clause") {
                collect_binding_identifiers(child_by_name(child, "left"), source, symbol, &found);
            } else if (node_type(child) == "for_clause") {
                TSNode fc_init = child_by_name(child, "initializer");
                if (!ts_node_is_null(fc_init) &&
                    node_declares_binding(fc_init, source, symbol, false)) {
                    return true;
                }
            }
        }
        return found;
    }
    if (t == "for_expression") {
        collect_binding_identifiers(child_by_name(for_node, "pattern"), source, symbol, &found);
        return found;
    }
    if (t == "for_range_loop") {
        collect_binding_identifiers(find_declarator_name(for_node), source, symbol, &found);
        return found;
    }
    return false;
}

bool has_enclosing_scope_container(TSNode node) {
    for (TSNode p = node; !ts_node_is_null(p); p = ts_node_parent(p)) {
        const std::string_view pt = node_type(p);
        if (type_in(p, kFunctionTypes) || type_in(p, kClassTypes) ||
            pt == "statement_block" || pt == "block" || pt == "compound_statement") {
            return true;
        }
    }
    return false;
}

bool is_top_level_import_binding(TSNode node) {
    if (has_enclosing_scope_container(ts_node_parent(node))) return false;
    for (TSNode p = ts_node_parent(node); !ts_node_is_null(p); p = ts_node_parent(p)) {
        const std::string_view pt = node_type(p);
        if (pt == "import_from_statement") {
            const TSNode mod = child_by_name(p, "module_name");
            if (!ts_node_is_null(mod) &&
                ts_node_start_byte(node) >= ts_node_start_byte(mod) &&
                ts_node_end_byte(node) <= ts_node_end_byte(mod)) {
                return false;
            }
            return true;
        }
        if (pt == "import_specifier" || pt == "import_statement" ||
            pt == "import_declaration" || pt == "use_declaration" || pt == "import_spec") {
            return true;
        }
    }
    return false;
}

bool node_is_excluded_context(TSNode n) {
    for (TSNode p = ts_node_parent(n); !ts_node_is_null(p); p = ts_node_parent(p)) {
        const std::string_view pt = node_type(p);
        if (pt == "template_substitution" || pt == "interpolation") {
            return false;  // code expression embedded inside template/f-string
        }
        if (pt == "comment" || pt == "line_comment" || pt == "block_comment" ||
            pt == "string" || pt == "template_string" || pt == "string_literal" ||
            pt == "interpreted_string_literal" || pt == "raw_string_literal" ||
            pt == "char_literal") {
            return true;
        }
    }
    return false;
}

bool is_hit_shadowed(TSNode n, TSNode target_declaration, std::string_view source,
                     const std::string& needle) {
    const std::uint32_t hit_start = ts_node_start_byte(n);
    const std::uint32_t hit_end = ts_node_end_byte(n);
    const bool has_target = !ts_node_is_null(target_declaration);
    const std::uint32_t target_start = has_target ? ts_node_start_byte(target_declaration) : 0;
    const std::uint32_t target_end = has_target ? ts_node_end_byte(target_declaration) : 0;

    for (TSNode ancestor = ts_node_parent(n); !ts_node_is_null(ancestor);
         ancestor = ts_node_parent(ancestor)) {
        const std::uint32_t anc_start = ts_node_start_byte(ancestor);
        const std::uint32_t anc_end = ts_node_end_byte(ancestor);
        if (has_target && target_start >= anc_start && target_end <= anc_end) {
            break;
        }
        const std::string_view t = node_type(ancestor);
        if (t == "catch_clause" || t == "except_clause") {
            if (catch_declares_shadow(ancestor, source, needle)) return true;
        } else if (t == "for_in_statement" || t == "for_statement" ||
                   t == "for_expression" || t == "for_range_loop") {
            if (for_clause_declares_shadow(ancestor, source, needle)) return true;
        } else if (t == "statement_block" || t == "block" || t == "compound_statement") {
            if (block_declares_local_shadow(ancestor, hit_start, source, needle)) return true;
        } else if (type_in(ancestor, kFunctionTypes)) {
            if (function_declares_param_shadow(ancestor, source, needle)) return true;
            // Only JS/TS `var` and `function_declaration` hoist across nested blocks.
            if (function_declares_hoisted_shadow(ancestor, source, needle)) return true;
        }
    }
    (void)hit_end;
    return false;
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

std::uint64_t AstEngine::mtime_of_ticks(const std::filesystem::path& path) {
    std::error_code ec;
    const auto ft = std::filesystem::last_write_time(platform::path_for_io(path), ec);
    if (ec) return 0;
    return static_cast<std::uint64_t>(ft.time_since_epoch().count());
}

TSTree* AstEngine::parse_source(const std::filesystem::path& path, std::string_view source) {
    assert_grammars_compatible();
    const Grammar grammar = grammar_of_path(path);
    if (grammar == Grammar::kNone || source.size() > 8 * 1024 * 1024) return nullptr;
    return ts_parser_parse_string(t_pool.get(grammar), nullptr, source.data(),
                                  static_cast<std::uint32_t>(source.size()));
}

std::shared_ptr<const AstEngine::CacheEntry> AstEngine::entry_for(const std::filesystem::path& path,
                                                                    Grammar g) {
    const std::string key = platform::path_to_utf8(platform::canonical_or_lexical(path));
    const auto touch_lru = [&](const std::string& cache_key) {
        const auto pos = lru_positions_.find(cache_key);
        if (pos != lru_positions_.end()) lru_order_.splice(lru_order_.begin(), lru_order_, pos->second);
    };
    const auto erase_lru = [&](const std::string& cache_key) {
        const auto cached = cache_.find(cache_key);
        if (cached == cache_.end()) return;
        const auto pos = lru_positions_.find(cache_key);
        if (pos != lru_positions_.end()) {
            lru_order_.erase(pos->second);
            lru_positions_.erase(pos);
        }
        cache_bytes_ -= cached->second->text.size() * 12;
        cache_.erase(cached);
    };
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::error_code ec;
        const std::uint64_t size = static_cast<std::uint64_t>(
            std::filesystem::file_size(platform::path_for_io(path), ec));
        if (ec) return nullptr;
        const std::uint64_t mtime = mtime_of_ticks(path);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = cache_.find(key);
            if (it != cache_.end() && it->second && it->second->mtime_ticks == mtime &&
                it->second->size == size) {
                touch_lru(key);
                return it->second;
            }
        }

        auto text = platform::read_file_text(path, 8 * 1024 * 1024);
        if (!text) return nullptr;

        // Revalidate after reading so a concurrent edit cannot be cached under
        // the pre-read stamp.
        std::error_code verify_ec;
        const std::uint64_t verify_size = static_cast<std::uint64_t>(
            std::filesystem::file_size(platform::path_for_io(path), verify_ec));
        const std::uint64_t verify_mtime = mtime_of_ticks(path);
        if (verify_ec || verify_size != size || verify_mtime != mtime) {
            if (attempt == 0) continue;
            return nullptr;
        }

        std::string local_text = std::move(*text);
        TSTree* raw = ts_parser_parse_string(t_pool.get(g), nullptr, local_text.data(),
                                             static_cast<std::uint32_t>(local_text.size()));
        if (!raw) return nullptr;

        auto entry = std::make_shared<CacheEntry>();
        entry->mtime_ticks = mtime;
        entry->size = size;
        entry->text = std::move(local_text);
        entry->tree.reset(raw);
        std::lock_guard<std::mutex> lock(mutex_);
        const auto existing = cache_.find(key);
        if (existing != cache_.end() && existing->second &&
            existing->second->mtime_ticks == mtime && existing->second->size == size) {
            touch_lru(key);
            return existing->second;
        }
        erase_lru(key);
        const std::size_t entry_bytes = entry->text.size() * 12;
        cache_[key] = entry;
        lru_order_.push_front(key);
        lru_positions_[key] = lru_order_.begin();
        cache_bytes_ += entry_bytes;
        while ((cache_.size() > kMaxCacheEntries || cache_bytes_ > kMaxCacheBytes) &&
               !lru_order_.empty()) {
            const std::string oldest = lru_order_.back();
            erase_lru(oldest);
        }
        return entry;
    }
    return nullptr;
}

AstEngine::Snapshot AstEngine::snapshot(const std::filesystem::path& path) {
    assert_grammars_compatible();
    const Grammar g = grammar_of_path(path);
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

namespace {

std::vector<SymbolHit> find_identifiers_in(const AstEngine::Snapshot& snap,
                                           std::string_view symbol) {
    std::vector<SymbolHit> out;
    if (!snap) return out;
    const std::string* text = snap.text;
    const TSNode root = snap.root();
    const std::string needle(symbol);
    std::vector<TSNode> matches;
    TSNode target_declaration{};

    // Pass 1: collect matching identifier nodes and resolve any top-level
    // declaration or import binding so hoisted declarations are seen before
    // earlier functions are checked for shadowing.
    walk_named(root, [&](TSNode n) {
        if (!is_identifier_type(node_type(n))) return;
        if (node_is_excluded_context(n)) return;
        if (node_text(n, *text) != needle) return;
        matches.push_back(n);
        if (!ts_node_is_null(target_declaration)) return;
        if (is_top_level_import_binding(n)) {
            target_declaration = n;
            return;
        }
        const TSNode parent = ts_node_parent(n);
        for (TSNode scope = parent; !ts_node_is_null(scope); scope = ts_node_parent(scope)) {
            if (!type_in(scope, kDefinitionNodeTypes)) continue;
            TSNode declared = find_declared_name(scope);
            if (!ts_node_is_null(declared) &&
                ts_node_start_byte(declared) <= ts_node_start_byte(n) &&
                ts_node_end_byte(declared) >= ts_node_end_byte(n)) {
                if (!has_enclosing_scope_container(ts_node_parent(scope))) {
                    target_declaration = declared;
                }
                break;
            }
            if (ts_node_start_byte(scope) < ts_node_start_byte(parent)) break;
        }
    });

    // Pass 2: classify each hit and compute lexical-scope shadowing.
    out.reserve(matches.size());
    for (const TSNode n : matches) {
        SymbolHit hit;
        hit.name = needle;
        hit.start_byte = ts_node_start_byte(n);
        hit.end_byte = ts_node_end_byte(n);
        hit.line = line_1based(n);
        const TSNode parent = ts_node_parent(n);
        hit.kind = "usage";
        if (!ts_node_is_null(parent)) {
            for (TSNode scope = parent; !ts_node_is_null(scope);
                 scope = ts_node_parent(scope)) {
                if (!type_in(scope, kDefinitionNodeTypes)) continue;
                TSNode declared = find_declared_name(scope);
                if (!ts_node_is_null(declared) &&
                    ts_node_start_byte(declared) <= ts_node_start_byte(n) &&
                    ts_node_end_byte(declared) >= ts_node_end_byte(n)) {
                    hit.kind = "definition";
                    break;
                }
                if (ts_node_start_byte(scope) < ts_node_start_byte(parent)) break;
            }
            if (hit.kind != "definition") {
                TSNode call = parent;
                while (!ts_node_is_null(call) &&
                       type_in(call, {"member_expression", "attribute", "selector_expression",
                                      "field_expression", "scoped_identifier", "qualified_identifier",
                                      "generic_function", "template_function"})) {
                    call = ts_node_parent(call);
                }
                if (type_in(call, {"call_expression", "call"})) {
                    TSNode callee = child_by_name(call, "function");
                    if (ts_node_is_null(callee)) callee = child_by_name(call, "name");
                    if (!ts_node_is_null(callee)) {
                        const TSNode terminal = terminal_callee_node(callee);
                        if (!ts_node_is_null(terminal) &&
                            ts_node_start_byte(terminal) == ts_node_start_byte(n) &&
                            ts_node_end_byte(terminal) == ts_node_end_byte(n)) {
                            hit.kind = "call";
                        }
                    }
                }
            }
            if (hit.kind != "definition" && hit.kind != "call") {
                if (node_type(n) == "type_identifier") hit.kind = "type";
                for (TSNode scope = parent; !ts_node_is_null(scope); scope = ts_node_parent(scope)) {
                    if (type_in(scope, {"type_annotation", "generic_type", "predefined_type",
                                        "type_arguments", "type_parameters", "union_type",
                                        "type_identifier"})) {
                        hit.kind = "type";
                        break;
                    }
                }
            }
        }
        TSNode scope = parent;
        while (!ts_node_is_null(scope)) {
            if (type_in(scope, kScopeTypes)) {
                std::string scope_name = scope_name_of(scope, *text);
                if (!scope_name.empty()) {
                    hit.scope = std::move(scope_name);
                    break;
                }
            }
            scope = ts_node_parent(scope);
        }
        hit.node_kind = std::string(node_type(n));
        if (!ts_node_is_null(parent) && node_type(parent) == "import_specifier") {
            hit.node_kind = "import_specifier";
        }
        hit.shadowed = is_hit_shadowed(n, target_declaration, *text, needle);
        out.push_back(std::move(hit));
    }
    return out;
}

}  // namespace

std::vector<SymbolHit> AstEngine::find_identifier_nodes(const std::filesystem::path& path,
                                                        std::string_view symbol) {
    return find_identifiers_in(snapshot(path), symbol);
}

std::vector<SymbolHit> AstEngine::find_identifier_nodes(const std::filesystem::path& path,
                                                        std::string_view source,
                                                        std::string_view symbol) {
    return find_identifiers_in(snapshot(path, source), symbol);
}

std::vector<OutlineEntry> AstEngine::outline(const std::filesystem::path& path) {
    std::vector<OutlineEntry> out;
    const Snapshot snap = snapshot(path);
    if (!snap) return out;
    const std::string root_scope;
    collect_outline(snap.root(), *snap.text, grammar_of_path(path), root_scope, false, out);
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
                std::string caller = scope_name_of(scope, *text);
                if (!caller.empty()) {
                    site.caller = std::move(caller);
                    break;
                }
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
    collect_functions(snap.root(), *snap.text, grammar_of_path(path), out);
    return out;
}

std::vector<FunctionInfo> AstEngine::functions(const std::filesystem::path& path, std::string_view source) {
    std::vector<FunctionInfo> out;
    const Snapshot snap = snapshot(path, source);
    if (!snap) return out;
    collect_functions(snap.root(), *snap.text, grammar_of_path(path), out);
    return out;
}

std::vector<AstNodeRange> AstEngine::node_ranges(const std::filesystem::path& path,
                                                 std::initializer_list<std::string_view> types) {
    return collect_node_ranges(snapshot(path), types);
}

std::vector<AstNodeRange> AstEngine::node_ranges(const std::filesystem::path& path, std::string_view source,
                                                 std::initializer_list<std::string_view> types) {
    return collect_node_ranges(snapshot(path, source), types);
}

namespace {

std::string enclosing_scope_in(const AstEngine::Snapshot& snap, std::size_t line_1based) {
    if (!snap) return {};
    TSPoint point{static_cast<std::uint32_t>(line_1based == 0 ? 0 : line_1based - 1), 0};
    TSNode node = ts_node_descendant_for_point_range(snap.root(), point, point);
    if (ts_node_is_null(node)) return {};
    while (!ts_node_is_null(node)) {
        if (type_in(node, kScopeTypes)) {
            std::string name = scope_name_of(node, *snap.text);
            if (!name.empty()) return name;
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
        if (t == "import_spec") {
            TSNode src = child_by_name(n, "path");
            if (!ts_node_is_null(src)) out.push_back(strip_quotes(node_text(src, *text)));
        } else if (t == "import_statement") {
            if (node_type(ts_node_parent(n)) == "import_from_statement") return;
            TSNode src = child_by_name(n, "source");
            if (!ts_node_is_null(src)) {
                out.push_back(strip_quotes(node_text(src, *text)));
                return;
            }
            const std::uint32_t count = ts_node_named_child_count(n);
            for (std::uint32_t i = 0; i < count; ++i) {
                const TSNode name = ts_node_named_child(n, i);
                if (type_in(name, {"dotted_name", "aliased_import"})) {
                    TSNode value = child_by_name(name, "name");
                    if (ts_node_is_null(value)) value = name;
                    out.push_back(strip_quotes(node_text(value, *text)));
                }
            }
        } else if (t == "import_from_statement") {
            TSNode src = child_by_name(n, "module_name");
            if (!ts_node_is_null(src)) {
                const std::string mod = strip_quotes(node_text(src, *text));
                const bool all_dots = !mod.empty() &&
                                      mod.find_first_not_of('.') == std::string::npos;
                if (all_dots) {
                    bool emitted_member = false;
                    const std::uint32_t count = ts_node_named_child_count(n);
                    for (std::uint32_t i = 0; i < count; ++i) {
                        const TSNode child = ts_node_named_child(n, i);
                        if (child.id == src.id) continue;
                        if (type_in(child, {"dotted_name", "aliased_import"})) {
                            TSNode name = child_by_name(child, "name");
                            if (ts_node_is_null(name)) name = child;
                            const std::string member = strip_quotes(node_text(name, *text));
                            if (!member.empty()) {
                                out.push_back(mod + member);
                                emitted_member = true;
                            }
                        }
                    }
                    if (!emitted_member) out.push_back(mod);
                } else {
                    out.push_back(mod);
                }
            }
        } else if (t == "import_declaration" || t == "export_statement") {
            TSNode src = child_by_name(n, "source");
            if (!ts_node_is_null(src)) out.push_back(strip_quotes(node_text(src, *text)));
        } else if (t == "call_expression") {
            TSNode fn = child_by_name(n, "function");
            if (!ts_node_is_null(fn)) {
                const std::string fn_text = node_text(fn, *text);
                if (fn_text == "import" || fn_text == "require") {
                    TSNode args = child_by_name(n, "arguments");
                    if (!ts_node_is_null(args)) {
                        const TSNode first = ts_node_named_child(args, 0);
                        if (!ts_node_is_null(first) &&
                            type_in(first, {"string", "string_literal", "interpreted_string_literal"})) {
                            out.push_back(strip_quotes(node_text(first, *text)));
                        }
                    }
                }
            }
        } else if (t == "preproc_include") {
            const std::uint32_t count = ts_node_named_child_count(n);
            for (std::uint32_t i = 0; i < count; ++i) {
                const TSNode target = ts_node_named_child(n, i);
                if (type_in(target, {"string_literal", "system_lib_string"})) {
                    const std::string spec = node_text(target, *text);
                    out.push_back(node_type(target) == "system_lib_string" ? spec
                                                                          : strip_quotes(spec));
                }
            }
        } else if (t == "mod_item") {
            bool has_body = false;
            const std::uint32_t count = ts_node_child_count(n);
            for (std::uint32_t i = 0; i < count; ++i) {
                if (node_type(ts_node_child(n, i)) == "{") has_body = true;
            }
            TSNode name = child_by_name(n, "name");
            if (!has_body && !ts_node_is_null(name)) {
                out.push_back("mod:" + node_text(name, *text));
            }
        } else if (t == "use_declaration") {
            TSNode src = child_by_name(n, "argument");
            if (!ts_node_is_null(src)) out.push_back(node_text(src, *text));
        }
    });
    return out;
}

}  // namespace vibezoo::ast
