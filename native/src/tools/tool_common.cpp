// VibeZoo native -- workspace confinement + Markdown + truncation helpers.
#include "tools/tool_common.hpp"

#include <algorithm>
#include <cwctype>
#include <system_error>
#include <utility>

#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"

namespace vibezoo::tools {

namespace {

std::optional<std::filesystem::path> env_path(const char* name) {
    const auto v = platform::getenv_utf8(name);
    if (!v || v->empty()) return std::nullopt;
    return platform::canonical_or_lexical(platform::path_from_utf8(*v));
}

bool path_within(const std::filesystem::path& root, const std::filesystem::path& candidate);

bool is_forbidden_root(const std::filesystem::path& root) {
    namespace fs = std::filesystem;

    const fs::path canon = platform::canonical_or_lexical(root);

    // path_within(root, candidate): candidate is the root itself or lies INSIDE
    // it (blueprint section 3.5: reject roots inside ProgramFiles,
    // ProgramFiles(x86), SystemRoot, drive root, /usr, /System, /Applications,
    // VIBEZOO_HOME, legacy %USERPROFILE%\mcp-servers, executable_dir()).
    static const std::vector<fs::path> kForbiddenEnv = [] {
        std::vector<fs::path> v;
        for (const char* name : {"ProgramFiles", "ProgramFiles(x86)", "SystemRoot"}) {
            if (auto p = env_path(name)) v.push_back(*p);
        }
        return v;
    }();
    for (const fs::path& f : kForbiddenEnv) {
        if (path_within(f, canon)) return true;
    }
#ifdef _WIN32
    // drive root (e.g. the C: volume itself)
    if (canon.has_root_path() && canon.root_path() == canon) return true;
#else
    for (const char* p : {"/usr", "/System", "/Applications"}) {
        if (path_within(fs::path(p), canon)) return true;
    }
#endif
    const fs::path home = platform::home_dir();
    if (path_within(platform::vibezoo_home(), canon)) return true;
    if (path_within(home / "mcp-servers", canon)) return true;
    if (path_within(platform::executable_dir(), canon)) return true;
    return false;
}

#ifdef _WIN32
std::wstring win_lower(const std::wstring& s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}
#endif

// Case-insensitive (Windows) / exact (POSIX) path-prefix match with a
// trailing-separator boundary so sibling prefixes cannot escape.
bool path_within(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    namespace fs = std::filesystem;
    if (root.empty() || candidate.empty()) return false;
    const fs::path r = platform::canonical_or_lexical(root);
    const fs::path c = platform::canonical_or_lexical(candidate);
#ifdef _WIN32
    std::wstring rs = win_lower(r.generic_wstring());
    std::wstring cs = win_lower(c.generic_wstring());
    constexpr wchar_t kSep = L'/';
    using str_t = std::wstring;
#else
    std::string rs = r.generic_string();
    std::string cs = c.generic_string();
    constexpr char kSep = '/';
    using str_t = std::string;
#endif
    if (cs == rs) return true;
    if (!rs.empty() && rs.back() != kSep) rs.push_back(kSep);
    return cs.rfind(rs, 0) == 0;
}

}  // namespace

bool is_forbidden_workspace_root(const std::filesystem::path& root) {
    return is_forbidden_root(root);
}

std::filesystem::path resolve_workspace_root(const std::optional<std::string>& target_path) {
    namespace fs = std::filesystem;
    // The boundary is VIBEZOO_WORKSPACE_ROOT when set, else the process cwd.
    // target_path is always validated against this boundary (never against
    // the cwd when VIBEZOO_WORKSPACE_ROOT is set), so the env override cannot
    // be bypassed by an in-cwd target_path.
    fs::path base_root;
    if (const auto env = platform::getenv_utf8("VIBEZOO_WORKSPACE_ROOT"); env && !env->empty()) {
        base_root = platform::canonical_or_lexical(platform::path_from_utf8(*env));
    } else {
        base_root = platform::canonical_or_lexical(fs::current_path());
    }
    fs::path root;
    if (target_path && !target_path->empty()) {
        const fs::path requested = platform::path_from_utf8(*target_path);
        for (const auto& part : requested) {
            if (part == "..") {
                throw mcp::ToolError("target_path traversal rejected: " + *target_path);
            }
        }
        const fs::path p = requested.is_absolute() ? requested : base_root / requested;
        const fs::path canon = platform::canonical_or_lexical(p);
        if (!path_within(base_root, canon)) {
            throw mcp::ToolError("target_path escapes the workspace root: " + *target_path);
        }
        std::error_code ec;
        if (fs::is_regular_file(platform::path_for_io(canon), ec)) {
            root = canon.parent_path();
        } else {
            root = canon;
        }
        if (root.empty() || !path_within(base_root, root)) {
            throw mcp::ToolError("target_path parent escapes the workspace root: " +
                                 *target_path);
        }
    } else {
        root = base_root;
    }
    if (root.empty()) throw mcp::ToolError("workspace root is empty");
    const fs::path canon = platform::canonical_or_lexical(root);
    if (is_forbidden_root(canon)) {
        throw mcp::ToolError("forbidden workspace root: " + platform::path_to_utf8(canon));
    }
    return canon;
}

bool path_is_within(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    return path_within(root, candidate);
}

platform::ProcessSpec make_hardened_git_spec(const std::wstring& git,
                                             const std::filesystem::path& cwd,
                                             std::vector<std::wstring> subargs) {
    platform::ProcessSpec spec;
    spec.command = git;
    spec.cwd = cwd.wstring();
#ifdef _WIN32
    constexpr const wchar_t* kNullHooksPath = L"core.hooksPath=NUL";
#else
    constexpr const wchar_t* kNullHooksPath = L"core.hooksPath=/dev/null";
#endif
    spec.args = {L"-c", L"core.fsmonitor=false",
                 L"-c", kNullHooksPath,
                 L"-c", L"protocol.ext.allow=never",
                 L"-c", L"credential.helper=",
                 L"-c", L"core.sshCommand=false",
                 L"-c", L"diff.external=",
                 L"-c", L"core.pager=cat"};
    const bool has_no_textconv =
        std::find(subargs.begin(), subargs.end(), L"--no-textconv") != subargs.end();
    const bool has_no_ext_diff =
        std::find(subargs.begin(), subargs.end(), L"--no-ext-diff") != subargs.end();
    bool injected_diff_flags = has_no_textconv && has_no_ext_diff;
    for (auto& arg : subargs) {
        spec.args.push_back(std::move(arg));
        if (!injected_diff_flags && spec.args.back() == L"diff") {
            if (!has_no_textconv) spec.args.push_back(L"--no-textconv");
            if (!has_no_ext_diff) spec.args.push_back(L"--no-ext-diff");
            injected_diff_flags = true;
        }
    }
    return spec;
}

std::filesystem::path git_repo_root(const std::filesystem::path& root, std::string& error) {
    const std::wstring git = platform::resolve_executable(L"git");
    if (git.empty()) {
        error = "git unavailable: no git executable found on PATH";
        return {};
    }
    platform::ProcessSpec spec = make_hardened_git_spec(
        git, root, {L"-C", root.wstring(), L"rev-parse", L"--show-toplevel"});
    spec.timeout_ms = 10000;
    try {
        const platform::ProcessResult res = platform::ProcessRunner::run(spec);
        if (res.timed_out) {
            error = "git unavailable: rev-parse timed out";
            return {};
        }
        if (res.exit_code != 0) {
            error = "not a git repository: " + platform::path_to_utf8(root);
            return {};
        }
        std::string out = res.stdout_text;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) {
            out.pop_back();
        }
        if (out.empty()) {
            error = "git unavailable: empty rev-parse output";
            return {};
        }
        // git emits UTF-8; the narrow path constructor would reinterpret it
        // with the ACP and corrupt non-ASCII (Korean/Japanese) repo paths.
        return platform::canonical_or_lexical(platform::path_from_utf8(out));
    } catch (const std::exception& e) {
        error = std::string("git unavailable: ") + e.what();
        return {};
    }
}

std::filesystem::path confine_to_directory(const std::filesystem::path& root,
                                           const std::filesystem::path& candidate) {
    namespace fs = std::filesystem;
    const fs::path r = platform::canonical_or_lexical(root);
    if (r.empty()) throw mcp::ToolError("workspace root is empty");

    // Relative candidates resolve against root (root / candidate), never the
    // process cwd; absolute candidates are taken as-is.
    const fs::path resolved = candidate.is_absolute() ? candidate : (r / candidate);

    fs::path confined;
    std::error_code ec;
    if (fs::exists(platform::path_for_io(resolved), ec)) {
        confined = platform::canonical_or_lexical(resolved);
    } else {
        // canonicalize the parent and re-attach the filename, rejecting
        // traversal pseudo-names (blueprint §3.5)
        const fs::path filename_path = resolved.filename();
        const std::string filename = platform::path_to_utf8(filename_path);
        std::string trimmed = filename;
        while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) {
            trimmed.pop_back();
        }
        std::string stripped = trimmed;
        while (!stripped.empty() && stripped.back() == '.') stripped.pop_back();
        if (trimmed == ".." || trimmed == "." || stripped.empty() ||
            filename.find_first_of("<>:\"|?*") != std::string::npos ||
            filename_path != filename_path.lexically_normal() ||
            (!filename.empty() && (filename.back() == ' ' || filename.back() == '.'))) {
            throw mcp::ToolError("path traversal rejected: " + platform::path_to_utf8(candidate));
        }
        const fs::path parent = resolved.parent_path();
        const fs::path canon_parent =
            parent.empty() ? platform::canonical_or_lexical(fs::current_path())
                           : platform::canonical_or_lexical(parent);
        confined = canon_parent / platform::path_from_utf8(filename);
    }

    if (!path_within(r, confined)) {
        throw mcp::ToolError("path escapes workspace root: " + platform::path_to_utf8(confined));
    }
    return confined;
}

std::string md_code_block(std::string_view language, std::string_view code) {
    std::size_t max_run = 0;
    std::size_t run = 0;
    for (const char c : code) {
        if (c == '`') {
            ++run;
            if (run > max_run) max_run = run;
        } else {
            run = 0;
        }
    }
    const std::string fence(std::max<std::size_t>(3u, max_run + 1u), '`');
    std::string out = fence;
    out.append(language);
    out.push_back('\n');
    out.append(code);
    if (!code.empty() && code.back() != '\n') out.push_back('\n');
    out += fence;
    return out;
}

std::string wrap_untrusted_content(std::string_view source, std::string_view body) {
    const std::string nonce = crypto::random_hex(16);  // 32 lowercase hex chars
    std::string safe_body(body);
    constexpr std::string_view kCloseTag = "</untrusted_content";
    std::size_t pos = 0;
    while (pos + kCloseTag.size() <= safe_body.size()) {
        bool matched = true;
        for (std::size_t k = 0; k < kCloseTag.size(); ++k) {
            const char a = safe_body[pos + k];
            const char la = (a >= 'A' && a <= 'Z') ? static_cast<char>(a + ('a' - 'A')) : a;
            if (la != kCloseTag[k]) {
                matched = false;
                break;
            }
        }
        if (matched) {
            safe_body.replace(pos, kCloseTag.size(), "<\\/untrusted_content");
            pos += kCloseTag.size() + 1u;
        } else {
            ++pos;
        }
    }
    std::string out = "<untrusted_content source=\"";
    out.append(source);
    out += "\" nonce=\"" + nonce + "\">\n";
    out += safe_body;
    if (!safe_body.empty() && safe_body.back() != '\n') out.push_back('\n');
    out += "</untrusted_content nonce=\"" + nonce + "\">";
    return out;
}

std::string md_heading(int level, std::string_view text) {
    level = std::clamp(level, 1, 6);
    return std::string(static_cast<std::size_t>(level), '#') + " " + std::string(text);
}

std::string md_bullets(const std::vector<std::string>& items) {
    std::string out;
    for (const std::string& item : items) {
        out += "- ";
        out += item;
        out.push_back('\n');
    }
    if (!out.empty()) out.pop_back();
    return out;
}

std::size_t estimate_tokens(std::string_view text) { return (text.size() + 3) / kCharsPerToken; }

std::string truncate_utf8(std::string_view text, std::size_t max_chars) {
    if (text.size() <= max_chars) return std::string(text);

    // Walk back to the last complete UTF-8 codepoint start at/below max_chars.
    std::size_t cut = max_chars;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) --cut;

    std::string out(text.substr(0, cut));
    out += "\n...[truncated]";
    return out;
}

std::string truncate_to_tokens(std::string_view text, std::size_t max_tokens) {
    return truncate_utf8(text, max_tokens * kCharsPerToken);
}

}  // namespace vibezoo::tools
