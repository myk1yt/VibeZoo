#pragma once

#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "tree_sitter/api.h"

namespace vibezoo::ast {

enum class Grammar {
    kNone = -1,
    kTypescript = 0,
    kTsx = 1,
    kJavascript = 2,
    kPython = 3,
    kGo = 4,
    kRust = 5,
    kCpp = 6,
    kCount = 7,
};

Grammar grammar_for_extension(std::string_view ext);
bool is_supported_source(const std::filesystem::path& p);

struct SymbolHit {
    std::string name;
    std::string kind;
    std::string scope;
    std::uint32_t start_byte = 0;
    std::uint32_t end_byte = 0;
    std::size_t line = 0;
    std::string node_kind;
    bool shadowed = false;
};

struct OutlineEntry {
    std::string name;
    std::string kind;
    bool exported = false;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
    std::string signature;
};

struct CallSite {
    std::string caller;
    std::string callee;
    std::size_t line = 0;
};

struct FunctionInfo {
    std::string name;
    std::string kind;
    bool exported = false;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
};

struct AstNodeRange {
    std::string type;
    std::uint32_t start_byte = 0;
    std::uint32_t end_byte = 0;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
    std::size_t nesting_depth = 0;
    std::string op_text;  // binary_expression: direct "&&" / "||" / "??" operator token
};

class AstEngine {
public:
    static AstEngine& instance();

    void assert_grammars_compatible();

    // A parsed snapshot whose tree AND text stay alive together through
    // `owner` (the shared cache entry). Every lookup captures ONE snapshot so
    // a concurrent cache eviction can never free the tree or hand back a
    // tree/text pair from different file versions. `source` overloads parse
    // the given in-memory text instead of reading the file from disk.
    struct Snapshot {
        std::shared_ptr<const void> owner;
        const TSTree* tree = nullptr;
        const std::string* text = nullptr;
        explicit operator bool() const { return tree != nullptr && text != nullptr; }
        TSNode root() const { return ts_tree_root_node(tree); }
    };

    Snapshot snapshot(const std::filesystem::path& path);
    Snapshot snapshot(const std::filesystem::path& path, std::string_view source);

    std::vector<SymbolHit> find_identifier_nodes(const std::filesystem::path& path,
                                                 std::string_view symbol);
    std::vector<SymbolHit> find_identifier_nodes(const std::filesystem::path& path,
                                                 std::string_view source,
                                                 std::string_view symbol);

    std::vector<OutlineEntry> outline(const std::filesystem::path& path);

    std::vector<CallSite> call_sites(const std::filesystem::path& path);

    std::vector<FunctionInfo> functions(const std::filesystem::path& path);
    std::vector<FunctionInfo> functions(const std::filesystem::path& path, std::string_view source);

    std::vector<AstNodeRange> node_ranges(const std::filesystem::path& path,
                                          std::initializer_list<std::string_view> types);
    std::vector<AstNodeRange> node_ranges(const std::filesystem::path& path, std::string_view source,
                                          std::initializer_list<std::string_view> types);

    std::string enclosing_scope(const std::filesystem::path& path, std::size_t line_1based);
    // Scope check against in-memory text (refactor patches that changed line
    // counts before this block are evaluated on the buffer, not the disk file).
    std::string enclosing_scope(const std::filesystem::path& path, std::string_view source,
                                std::size_t line_1based);

    std::vector<std::string> import_specifiers(const std::filesystem::path& path);

private:
    friend struct Snapshot;

    struct CacheEntry {
        std::uint64_t mtime_ticks = 0;
        std::uint64_t size = 0;
        std::string text;
        std::unique_ptr<TSTree, void (*)(TSTree*)> tree{nullptr, &ts_tree_delete};
    };

    using SharedEntry = std::shared_ptr<const CacheEntry>;

    AstEngine() = default;

    SharedEntry entry_for(const std::filesystem::path& path, Grammar g);
    TSTree* parse_source(const std::filesystem::path& path, std::string_view source);
    static std::uint64_t mtime_of_ticks(const std::filesystem::path& path);

    std::mutex mutex_;
    std::unordered_map<std::string, SharedEntry> cache_;
    std::list<std::string> lru_order_;
    std::unordered_map<std::string, std::list<std::string>::iterator> lru_positions_;
    std::size_t cache_bytes_ = 0;
    std::once_flag abi_once_;
};

}  // namespace vibezoo::ast
