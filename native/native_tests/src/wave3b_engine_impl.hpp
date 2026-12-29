#pragma once

#include "wave3b_engine.hpp"
#include "wave3b_engine_impl.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "ast/ast_engine.hpp"
#include "ast/import_resolver.hpp"
#include "harness.hpp"
#include "platform/process.hpp"

#include <windows.h>

namespace vibezoo::test {
namespace {

namespace fs = std::filesystem;

bool has_kind(const std::vector<vibezoo::ast::SymbolHit>& hits, std::string_view kind) {
    return std::any_of(hits.begin(), hits.end(), [&](const auto& hit) {
        return hit.node_kind == kind;
    });
}

void test_symbol_metadata(const fs::path& root) {
    auto& engine = vibezoo::ast::AstEngine::instance();
    const fs::path file = root / "metadata.ts";
    const std::string source =
        "import { foo } from 'x';\n"
        "const { foo: localFoo } = obj;\n"
        "const { bar } = obj;\n"
        "function owner() {\n"
        "  const { foo } = obj;\n"
        "  function inner(foo) { return foo; }\n"
        "  return { foo };\n"
        "}\n"
        "obj.foo;\n";
    vztest::write_text(file, source);
    const auto hits = engine.find_identifier_nodes(file, "foo");
    VZ_CHECK_MSG(has_kind(hits, "import_specifier"), "import identifier carries import_specifier kind");
    VZ_CHECK_MSG(has_kind(hits, "shorthand_property_identifier_pattern"),
                 "destructuring shorthand carries pattern kind");
    VZ_CHECK_MSG(has_kind(hits, "shorthand_property_identifier"),
                 "object literal shorthand carries shorthand kind");
    VZ_CHECK_MSG(has_kind(hits, "property_identifier"), "member property carries property kind");
    const auto bar_hits = engine.find_identifier_nodes(file, "bar");
    VZ_CHECK_MSG(bar_hits.size() == 1 &&
                     bar_hits.front().node_kind == "shorthand_property_identifier_pattern",
                 "non-shadowed destructuring shorthand kind is exact");

    const auto shadowed = engine.find_identifier_nodes(
        file, "foo");
    VZ_CHECK_MSG(std::count_if(shadowed.begin(), shadowed.end(),
                               [](const auto& hit) { return hit.shadowed; }) == 4,
                 "inner parameter, binding, and shorthand hits are shadowed (got " +
                     std::to_string(std::count_if(shadowed.begin(), shadowed.end(),
                                                  [](const auto& hit) { return hit.shadowed; })) + ")");
    VZ_CHECK_MSG(!shadowed.empty() && !shadowed.front().shadowed &&
                     shadowed.front().node_kind == "import_specifier",
                 "imported outer symbol is not marked shadowed");

    const fs::path disk_file = root / "buffer.ts";
    vztest::write_text(disk_file, "const foo = 1;\n");
    const std::string buffer_source = "function fromBuffer(foo) { return foo + 2; }\n";
    const auto buffer_hits = engine.find_identifier_nodes(disk_file, buffer_source, "foo");
    VZ_CHECK_MSG(buffer_hits.size() == 2 && buffer_hits[0].node_kind == "identifier",
                 "buffer overload parses supplied text and parameter node kind (got " +
                     std::to_string(buffer_hits.size()) + ")");
    VZ_CHECK(buffer_hits.size() == 2 && buffer_hits[1].name == "foo" &&
                 buffer_hits[1].end_byte <= std::string_view("function fromBuffer(foo) { return foo + 2; }\n").size());
    VZ_CHECK(vztest::read_text(disk_file) == "const foo = 1;\n");
}

void test_iterative_traversal(const fs::path& root) {
    auto& engine = vibezoo::ast::AstEngine::instance();
    const fs::path file = root / "deep.js";
    std::string source = "function deep(value) { return ";
    source.append(2000, '(');
    source += "value";
    source.append(2000, ')');
    source += "; }\ndeep(1);\n";
    vztest::write_text(file, source);
    const auto hits = engine.find_identifier_nodes(file, "value");
    VZ_CHECK_MSG(hits.size() == 2 && hits[0].kind == "usage" && hits[1].kind == "usage",
                 "2000-deep parens parses and visits identifier without stack overflow (got " +
                     std::to_string(hits.size()) + ")");
    VZ_CHECK(engine.functions(file).size() == 1);
    VZ_CHECK(engine.outline(file).size() == 1);
    VZ_CHECK(engine.call_sites(file).size() == 1);
    VZ_CHECK(!engine.node_ranges(file, {"identifier"}).empty());
    VZ_CHECK(engine.import_specifiers(file).empty());
}

void test_cache_lru(const fs::path& root) {
    auto& engine = vibezoo::ast::AstEngine::instance();
    const fs::path first = root / "cache_000.ts";
    vztest::write_text(first, "export function cached() { return 1; }\n");
    auto kept = engine.snapshot(first);
    VZ_CHECK(static_cast<bool>(kept));
    const auto initial_users = kept.owner.use_count();
    VZ_CHECK(initial_users >= 2);
    for (int i = 1; i < 300; ++i) {
        const fs::path file = root / ("cache_" + std::to_string(i) + ".ts");
        vztest::write_text(file, "export function cached() { return 2; }\n");
        VZ_CHECK(static_cast<bool>(engine.snapshot(file)));
    }
    VZ_CHECK_MSG(kept.owner.use_count() == 1,
                 "LRU evicts oldest entry after 300 distinct files (users=" +
                     std::to_string(kept.owner.use_count()) + ")");

    const std::string large_source(5 * 1024 * 1024, '/');
    const fs::path large_first = root / "cache_large_first.ts";
    const fs::path large_second = root / "cache_large_second.ts";
    vztest::write_text(large_first, large_source);
    vztest::write_text(large_second, large_source);
    auto large_kept = engine.snapshot(large_first);
    VZ_CHECK(static_cast<bool>(large_kept));
    VZ_CHECK(static_cast<bool>(engine.snapshot(large_second)));
    VZ_CHECK_MSG(large_kept.owner.use_count() == 1,
                 "64 MiB estimated byte budget evicts the older large entry");

    const fs::path changed = root / "cache_changed.ts";
    vztest::write_text(changed, "export function alpha() { return 1; }\n");
    auto before = engine.snapshot(changed);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    vztest::write_text(changed, "export function bravo() { return 2; }\n");
    auto after = engine.snapshot(changed);
    VZ_CHECK_MSG(static_cast<bool>(after) && after.text != before.text &&
                 after.text->find("bravo") != std::string::npos,
             "same-size edit invalidates cached snapshot after read revalidation");
}

void test_import_specifiers(const fs::path& root) {
    auto& engine = vibezoo::ast::AstEngine::instance();
    auto check = [&](const char* name, std::string_view source,
                     const std::vector<std::string>& expected) {
        const fs::path file = root / name;
        vztest::write_text(file, source);
        const auto actual = engine.import_specifiers(file);
        VZ_CHECK_MSG(actual == expected, std::string("import specifiers for ") + name +
                                              " (got " + std::to_string(actual.size()) + ": " +
                                              (actual.empty() ? "" : actual.front()) + ")");
    };
    check("imports.go", "package main\nimport \"fmt\"\nimport (\n \"os\"\n alias \"path\"\n)\n",
          {"fmt", "os", "path"});
    check("imports.py", "import os\nimport pkg.mod\nimport pkg.mod as alias\nfrom .utils import x\nfrom ..pkg.mod import y\n",
          {"os", "pkg.mod", "pkg.mod", ".utils", "..pkg.mod"});
    check("imports.cpp", "#include \"a/b.hpp\"\n#include <vector>\n",
          {"a/b.hpp", "<vector>"});
    check("imports.rs", "mod foo;\nuse crate::a::b;\nuse std::io::{self, Read};\n",
          {"mod:foo", "crate::a::b", "std::io::{self, Read}"});
    check("imports.ts", "import a from './a';\nexport { b } from './b';\nexport * from './c';\nconst d = import('./d');\n",
          {"./a", "./b", "./c", "./d"});
}

void test_import_resolution(const fs::path& root) {
    namespace imp = vibezoo::ast::imports;
    const fs::path ts_from = root / "src/main.ts";
    const fs::path dep = root / "src/dep.ts";
    const fs::path index = root / "src/pkg/index.tsx";
    const fs::path index_jsx = root / "src/jsx/index.jsx";
    const fs::path index_mjs = root / "src/mjs/index.mjs";
    const fs::path index_cjs = root / "src/cjs/index.cjs";
    const fs::path esm = root / "src/esm.mts";
    const fs::path cjs = root / "src/common.cts";
    const fs::path py_from = root / "pkg/sub/mod.py";
    const fs::path py_local = root / "pkg/sub/utils.py";
    const fs::path py_dep = root / "pkg/utils.py";
    const fs::path py_init = root / "pkg/sub/__init__.py";
    const fs::path cpp_from = root / "native/src/main.cpp";
    const fs::path cpp_local = root / "native/src/a/b.hpp";
    const fs::path cpp_include = root / "native/include/sys/x.hpp";
    const fs::path cpp_root = root / "native/common.hpp";
    const fs::path rs_from = root / "rust/src/lib.rs";
    const fs::path rs_mod = root / "rust/src/foo.rs";
    const fs::path rs_mod_dir = root / "rust/src/bar/mod.rs";
    const fs::path rs_crate = root / "rust/src/a/b.rs";
    const fs::path rs_crate_parent = root / "rust/src/a.rs";
    const fs::path css = root / "src/a.css";
    for (const auto& file : {dep, index, index_jsx, index_mjs, index_cjs, esm, cjs,
                             py_local, py_dep, py_init, cpp_local, cpp_include, cpp_root,
                             rs_mod, rs_mod_dir, rs_crate, rs_crate_parent, css}) {
        vztest::write_text(file, "// fixture\n");
    }
    auto resolves = [](const fs::path& actual, const fs::path& expected) {
        VZ_CHECK_MSG(!actual.empty() && actual == expected,
                     "resolves to " + expected.string() + " (got " + actual.string() + ")");
    };
    resolves(imp::resolve_import(root, ts_from, "./dep.js?raw#x", "typescript"), dep);
    resolves(imp::resolve_import(root, ts_from, "./pkg", "typescript"), index);
    resolves(imp::resolve_import(root, ts_from, "./jsx", "typescript"), index_jsx);
    resolves(imp::resolve_import(root, ts_from, "./mjs", "typescript"), index_mjs);
    resolves(imp::resolve_import(root, ts_from, "./cjs", "typescript"), index_cjs);
    resolves(imp::resolve_import(root, ts_from, "./esm.mjs", "typescript"), esm);
    resolves(imp::resolve_import(root, ts_from, "./common.cjs", "typescript"), cjs);
    resolves(imp::resolve_import(root, py_from, ".utils", "python"), py_local);
    resolves(imp::resolve_import(root, py_from, "..utils", "python"), py_dep);
    resolves(imp::resolve_import(root, py_from, ".", "python"), py_init);
    resolves(imp::resolve_import(root / "native", cpp_from, "a/b.hpp", "cpp"), cpp_local);
    resolves(imp::resolve_import(root / "native", cpp_from, "sys/x.hpp", "cpp"), cpp_include);
    resolves(imp::resolve_import(root / "native", cpp_from, "common.hpp", "cpp"), cpp_root);
    resolves(imp::resolve_import(root / "rust", rs_from, "mod:foo", "rust"), rs_mod);
    resolves(imp::resolve_import(root / "rust", rs_from, "mod:bar", "rust"), rs_mod_dir);
    resolves(imp::resolve_import(root / "rust", rs_from, "crate::a::b", "rust"), rs_crate);
    resolves(imp::resolve_import(root / "rust", rs_from, "crate::a::c", "rust"), rs_crate_parent);
    VZ_CHECK(imp::resolve_import(root, ts_from, "../../../Windows/win.ini", "typescript").empty());
    VZ_CHECK(imp::resolve_import(root, ts_from, "./a.css?raw", "typescript").empty());
    VZ_CHECK(imp::resolve_import(root, ts_from, "./missing.ts", "typescript").empty());
    VZ_CHECK(imp::resolve_import(root, ts_from, "react", "typescript").empty());
}

void test_signature_and_static_export(const fs::path& root) {
    auto& engine = vibezoo::ast::AstEngine::instance();
    const fs::path ts = root / "signature.ts";
    vztest::write_text(ts,
                       "export const fn = (opts: { a: number }) => {\n  return opts.a;\n};\n"
                       "export const value = 42;\n");
    const auto entries = engine.outline(ts);
    auto fn = std::find_if(entries.begin(), entries.end(), [](const auto& entry) {
        return entry.name == "fn";
    });
    VZ_CHECK(fn != entries.end() && fn->exported && fn->signature == "export const fn = (opts: { a: number }) =>");
    const auto symbols = engine.functions(ts);
    VZ_CHECK(std::any_of(symbols.begin(), symbols.end(), [](const auto& symbol) {
        return symbol.name == "value" && symbol.kind == "symbol" && symbol.exported;
    }));

    const fs::path cpp = root / "static.cpp";
    vztest::write_text(cpp, "static int hidden() { return 1; }\nint visible() { return 2; }\n");
    const auto cpp_entries = engine.outline(cpp);
    auto hidden = std::find_if(cpp_entries.begin(), cpp_entries.end(), [](const auto& entry) {
        return entry.name == "hidden";
    });
    auto visible = std::find_if(cpp_entries.begin(), cpp_entries.end(), [](const auto& entry) {
        return entry.name == "visible";
    });
    VZ_CHECK(hidden != cpp_entries.end() && !hidden->exported);
    VZ_CHECK(visible != cpp_entries.end() && visible->exported);
}

void test_resolve_executable_relative_path(const fs::path& root) {
    const fs::path bin = root / "resolve_executable_bin";
    vztest::write_text(bin / "sub" / "git.exe", "fixture");

    const DWORD needed = ::GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::wstring saved_path;
    bool had_path = false;
    if (needed > 0) {
        saved_path.resize(needed);
        const DWORD written = ::GetEnvironmentVariableW(L"PATH", saved_path.data(), needed);
        if (written > 0 && written < needed) {
            saved_path.resize(written);
            had_path = true;
        }
    }
    VZ_CHECK(::SetEnvironmentVariableW(L"PATH", bin.wstring().c_str()));
    VZ_CHECK_MSG(vibezoo::platform::resolve_executable(L"sub\\git.exe").empty(),
                 "FUP-030 resolve_executable rejects a relative path even when PATH contains it");
    if (had_path) {
        VZ_CHECK(::SetEnvironmentVariableW(L"PATH", saved_path.c_str()));
    } else {
        VZ_CHECK(::SetEnvironmentVariableW(L"PATH", nullptr));
    }
}

}  // namespace

void suite_wave3_engine(const fs::path& root) {
    test_symbol_metadata(root);
    test_iterative_traversal(root);
    test_cache_lru(root);
    test_import_specifiers(root);
    test_import_resolution(root);
    test_signature_and_static_export(root);
    test_resolve_executable_relative_path(root);
}

}  // namespace vibezoo::test
