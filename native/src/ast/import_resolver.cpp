#include "ast/import_resolver.hpp"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <initializer_list>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "platform/platform.hpp"

namespace vibezoo::ast::imports {
namespace {

namespace fs = std::filesystem;

std::string trim_copy(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return std::string(text.substr(begin, end - begin));
}

fs::path canonical_path(const fs::path& path) {
    std::error_code ec;
    fs::path result = fs::weakly_canonical(platform::path_for_io(path), ec);
    if (ec) result = path.lexically_normal();
    return result;
}

bool is_relative_specifier(const fs::path& path) {
    return !path.empty() && !path.is_absolute() && !path.has_root_name() &&
           !path.has_root_directory();
}

void append_extension_candidates(const fs::path& base, const std::vector<std::string>& extensions,
                                 std::vector<fs::path>* out) {
    for (const auto& extension : extensions) {
        fs::path candidate = base;
        candidate.replace_extension(extension);
        out->push_back(std::move(candidate));
    }
}

std::vector<fs::path> typescript_candidates(const fs::path& base) {
    std::vector<fs::path> out{base};
    std::string ext = base.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".js") {
        append_extension_candidates(base, {".ts", ".tsx", ".mts", ".cts"}, &out);
    } else if (ext == ".mjs") {
        append_extension_candidates(base, {".mts", ".ts", ".tsx", ".cts"}, &out);
    } else if (ext == ".cjs") {
        append_extension_candidates(base, {".cts", ".ts", ".tsx", ".mts"}, &out);
    } else if (ext.empty()) {
        append_extension_candidates(base, {".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".mjs", ".cjs"},
                                    &out);
    }
    for (const char* ext_name : {".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".mjs", ".cjs"}) {
        out.push_back(base / ("index" + std::string(ext_name)));
    }
    return out;
}

std::vector<fs::path> python_candidates(const fs::path& root, const fs::path& from,
                                        std::string_view specifier) {
    std::size_t dots = 0;
    while (dots < specifier.size() && specifier[dots] == '.') ++dots;
    fs::path base = from.parent_path();
    for (std::size_t i = 1; i < dots; ++i) base = base.parent_path();
    std::string module(specifier.substr(dots));
    std::replace(module.begin(), module.end(), '.', '/');
    if (dots == 0) base = root;
    if (!module.empty()) base /= platform::path_from_utf8(module);
    std::vector<fs::path> out;
    if (!module.empty()) {
        out.push_back(base);
        out.back().replace_extension(".py");
    }
    out.push_back(base / "__init__.py");
    return out;
}

std::vector<fs::path> rust_candidates(const fs::path& root, const fs::path& from,
                                      std::string_view specifier) {
    std::vector<fs::path> out;
    if (specifier.starts_with("mod:")) {
        const std::string name(specifier.substr(4));
        if (name.empty() || name == "." || name == ".." ||
            name.find_first_of("/\\:") != std::string::npos) return out;
        fs::path base = from.parent_path() / platform::path_from_utf8(name);
        out.push_back(base);
        out.back().replace_extension(".rs");
        out.push_back(base / "mod.rs");
        return out;
    }
    if (!specifier.starts_with("crate::")) return out;
    std::string path_text(specifier.substr(7));
    std::replace(path_text.begin(), path_text.end(), ':', '/');
    while (path_text.ends_with('/')) path_text.pop_back();
    if (path_text.empty()) return out;
    fs::path base = root / "src" / platform::path_from_utf8(path_text);
    out.push_back(base);
    out.back().replace_extension(".rs");
    fs::path parent = base.parent_path();
    parent.replace_extension(".rs");
    out.push_back(parent);
    return out;
}

bool language_is(std::string_view language, std::initializer_list<std::string_view> names) {
    return std::find(names.begin(), names.end(), language) != names.end();
}

}  // namespace

bool path_is_within(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    if (root.empty() || candidate.empty()) return false;
    const fs::path r = canonical_path(root);
    const fs::path c = canonical_path(candidate);
    if (r.empty() || c.empty()) return false;
#ifdef _WIN32
    auto fold = [](std::wstring text) {
        std::transform(text.begin(), text.end(), text.begin(),
                       [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
        return text;
    };
    std::wstring rs = fold(r.generic_wstring());
    std::wstring cs = fold(c.generic_wstring());
    constexpr wchar_t kSep = L'/';
#else
    std::string rs = r.generic_string();
    std::string cs = c.generic_string();
    constexpr char kSep = '/';
#endif
    if (cs == rs) return true;
    if (rs.back() != kSep) rs.push_back(kSep);
    return cs.rfind(rs, 0) == 0;
}

std::filesystem::path resolve_import(const std::filesystem::path& root,
                                     const std::filesystem::path& from,
                                     std::string_view specifier,
                                     std::string_view language) {
    if (root.empty() || from.empty()) return {};
    std::string clean = trim_copy(specifier);
    const std::size_t suffix = clean.find_first_of("?#");
    if (suffix != std::string::npos) clean.erase(suffix);
    clean = trim_copy(clean);
    if (clean.size() >= 2 &&
        ((clean.front() == '"' && clean.back() == '"') ||
         (clean.front() == '\'' && clean.back() == '\'') ||
         (clean.front() == '<' && clean.back() == '>'))) {
        clean = clean.substr(1, clean.size() - 2);
    }
    if (clean.empty() || clean.find('\0') != std::string::npos) return {};
    const fs::path root_path = canonical_path(root);
    const fs::path from_path = canonical_path(from);
    if (root_path.empty() || !path_is_within(root_path, from_path)) return {};

    std::vector<fs::path> candidates;
    if (language_is(language, {"typescript", "tsx", "javascript", "js", "ts"})) {
        const fs::path spec = platform::path_from_utf8(clean);
        if (!is_relative_specifier(spec) || !clean.starts_with(".")) return {};
        const std::string extension = spec.extension().string();
        std::string lower_extension = extension;
        std::transform(lower_extension.begin(), lower_extension.end(), lower_extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!lower_extension.empty() &&
            !language_is(lower_extension, {".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".mjs", ".cjs"})) {
            return {};
        }
        candidates = typescript_candidates(from_path.parent_path() / spec);
    } else if (language_is(language, {"python", "py"})) {
        candidates = python_candidates(root_path, from_path, clean);
    } else if (language_is(language, {"cpp", "c++", "c"})) {
        const fs::path spec = platform::path_from_utf8(clean);
        if (!is_relative_specifier(spec)) return {};
        candidates = {from_path.parent_path() / spec, root_path / spec,
                      root_path / "src" / spec, root_path / "include" / spec};
    } else if (language_is(language, {"rust", "rs"})) {
        candidates = rust_candidates(root_path, from_path, clean);
    } else if (language_is(language, {"go"})) {
        if (!clean.starts_with(".")) return {};
        const fs::path spec = platform::path_from_utf8(clean);
        if (!is_relative_specifier(spec)) return {};
        candidates.push_back(from_path.parent_path() / spec);
    } else {
        return {};
    }

    for (const fs::path& candidate : candidates) {
        if (!path_is_within(root_path, candidate)) continue;
        std::error_code ec;
        if (!fs::is_regular_file(platform::path_for_io(candidate), ec) || ec) continue;
        const fs::path resolved = canonical_path(candidate);
        if (!path_is_within(root_path, resolved)) return {};
        return resolved;
    }
    return {};
}

}  // namespace vibezoo::ast::imports
