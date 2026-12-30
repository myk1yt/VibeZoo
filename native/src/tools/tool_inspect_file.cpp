// VibeZoo native -- vz_inspect_file: dropzone listing and multimodal routing
// (image SSA v3 + OCR + inline image, DOCX, PDF, multi-encoding text).
#include "tools/tool_inspect_file.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "mcp/tool_schemas.hpp"
#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"
#include "storage/ipc_state.hpp"
#include "settings.hpp"
#include "tools/tool_common.hpp"
#include "vision/doc_extractor.hpp"
#include "vision/ocr_engine.hpp"
#include "vision/ssa_engine.hpp"

namespace vibezoo::tools {

// Resolves the effective tesseract language for a file (exposed for tests).
std::string resolve_ocr_lang(const std::string& requested, const std::filesystem::path& file);

namespace {

using json = mcp::json;

std::string format_str(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n <= 0) return std::string();
    if (static_cast<std::size_t>(n) < sizeof(buf)) {
        return std::string(buf, static_cast<std::size_t>(n));
    }
    std::string out(static_cast<std::size_t>(n) + 1, '\0');
    va_start(args, fmt);
    std::vsnprintf(out.data(), out.size(), fmt, args);
    va_end(args);
    out.resize(static_cast<std::size_t>(n));
    return out;
}

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string arg_string(const json& args, const char* key, const std::string& def = {}) {
    const auto it = args.find(key);
    if (it != args.end() && it->is_string()) return it->get<std::string>();
    return def;
}

bool arg_bool(const json& args, const char* key, bool def) {
    const auto it = args.find(key);
    if (it == args.end()) return def;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0.0;
    if (it->is_string()) {
        const std::string s = to_lower(it->get<std::string>());
        if (s == "true" || s == "1") return true;
        if (s == "false" || s == "0") return false;
    }
    return def;
}

mcp::ToolResult text_result(std::string text) {
    mcp::ToolResult result;
    result.text = std::move(text);
    return result;
}

mcp::ToolResult error_result(std::string text) {
    mcp::ToolResult result;
    result.text = std::move(text);
    result.is_error = true;
    return result;
}

    std::string path_to_utf8(const std::filesystem::path& p) {
    return platform::path_to_utf8(p);
}

std::string format_time_utc(std::int64_t epoch_ms) {
    if (epoch_ms <= 0) return "(unknown)";
    const std::time_t t = static_cast<std::time_t>(epoch_ms / 1000);
    std::tm tm{};
#ifdef _WIN32
    if (gmtime_s(&tm, &t) != 0) return std::to_string(epoch_ms);
#else
    if (gmtime_r(&t, &tm) == nullptr) return std::to_string(epoch_ms);
#endif
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", tm.tm_year + 1900,
                  tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

std::int64_t mtime_ms(const std::filesystem::path& p) {
    std::error_code ec;
    const auto ftime = std::filesystem::last_write_time(p, ec);
    if (ec) return 0;
    const auto delta = ftime - std::filesystem::file_time_type::clock::now();
    const auto sctp = std::chrono::system_clock::now() +
                      std::chrono::duration_cast<std::chrono::system_clock::duration>(delta);
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(sctp.time_since_epoch()).count());
}

std::string format_size(std::int64_t bytes) {
    if (bytes < 0) return "(unknown)";
    if (bytes < 1024) return std::to_string(bytes) + " B";
    if (bytes < 1024 * 1024) return format_str("%.1f KB", static_cast<double>(bytes) / 1024.0);
    return format_str("%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

const char* const kImageExts[] = {".png", ".jpg", ".jpeg", ".webp", ".bmp",
                                  ".gif", ".tga"};
const char* const kTextExts[] = {".txt",  ".md",  ".markdown", ".rst",  ".json", ".jsonc",
                                 ".yaml", ".yml", ".csv",      ".tsv",  ".xml",  ".toml",
                                 ".ini",  ".cfg", ".conf",     ".log",  ".properties"};
const char* const kCodeExts[] = {".py",   ".js",   ".mjs",  ".cjs",  ".ts",   ".tsx",  ".jsx",
                                 ".java", ".c",    ".h",    ".cc",   ".cpp",  ".cxx",  ".hpp",
                                 ".hh",   ".hxx",  ".cs",   ".go",   ".rs",   ".rb",   ".php",
                                 ".swift", ".kt",  ".kts",  ".scala", ".sh",  ".bash", ".zsh",
                                 ".bat",  ".cmd",  ".ps1",  ".vue",  ".svelte", ".sql", ".css",
                                 ".scss", ".less", ".html", ".htm",  ".lua",  ".dart", ".gradle",
                                 ".cmake", ".r",   ".pl",   ".zig",  ".proto", ".graphql", ".gql"};

template <std::size_t N>
bool ext_in(const std::string& ext, const char* const (&list)[N]) {
    for (const char* e : list) {
        if (ext == e) return true;
    }
    return false;
}

std::string mime_for_ext(const std::string& ext) {
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".webp") return "image/webp";
    if (ext == ".bmp") return "image/bmp";
    if (ext == ".gif") return "image/gif";
    if (ext == ".tga") return "image/x-tga";
    if (ext == ".docx") return "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
    if (ext == ".pdf") return "application/pdf";
    if (ext == ".json") return "application/json";
    if (ext == ".md") return "text/markdown";
    if (ext == ".txt" || ext == ".log") return "text/plain";
    if (ext_in(ext, kImageExts)) return "image/" + (ext.empty() ? std::string("png") : ext.substr(1));
    if (ext_in(ext, kTextExts) || ext_in(ext, kCodeExts)) return "text/plain";
    return "application/octet-stream";
}

std::string sniff_category(const std::filesystem::path& path) {
    const auto bytes = platform::read_file_bytes(path, 256u * 1024u);
    if (!bytes || bytes->empty()) return "binary";
    const std::vector<std::uint8_t>& b = *bytes;
    // UTF-16 BOMs must be recognized before the NUL-byte binary rule: every
    // ASCII UTF-16 text file contains NUL bytes.
    if (b.size() >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) {
        return "text";
    }
    const std::size_t sample = std::min<std::size_t>(b.size(), 4096);
    std::size_t nul_total = 0;
    std::size_t nul_even = 0;
    std::size_t nul_odd = 0;
    for (std::size_t i = 0; i < sample; ++i) {
        if (b[i] != 0) continue;
        ++nul_total;
        if ((i & 1u) == 0) ++nul_even;
        else ++nul_odd;
    }
    if (nul_total > 0) {
        // BOM-less UTF-16: the NUL bytes of ASCII characters stack up on one
        // byte parity (odd for LE, even for BE).
        if (nul_total >= 4 && (nul_even == 0 || nul_odd == 0)) return "text";
        return "binary";
    }
    if (vision::is_valid_utf8(b.data(), b.size())) return "text";
    const vision::TextDecodeResult decoded = vision::decode_text_bytes(b.data(), b.size());
    if (decoded.ok && (decoded.encoding == "cp949" || decoded.encoding == "shift-jis" ||
                       decoded.encoding == "utf-16le" || decoded.encoding == "utf-16be")) {
        return "text";
    }
    return "binary";
}

std::string category_for(const std::filesystem::path& path, const std::string& ext) {
    if (ext_in(ext, kImageExts)) return "image";
    if (ext == ".docx") return "docx";
    if (ext == ".pdf") return "pdf";
    if (ext_in(ext, kTextExts)) return "text";
    if (ext_in(ext, kCodeExts)) return "code";
    return sniff_category(path);
}

std::string hex_preview(const std::vector<std::uint8_t>& bytes, std::size_t max_bytes) {
    const std::size_t limit = std::min(bytes.size(), max_bytes);
    std::string out;
    for (std::size_t off = 0; off < limit; off += 16) {
        std::string line = format_str("%08zx  ", off);
        for (std::size_t i = 0; i < 16; ++i) {
            if (off + i < limit) line += format_str("%02x ", static_cast<unsigned>(bytes[off + i]));
            else line += "   ";
        }
        line += " ";
        for (std::size_t i = 0; i < 16 && off + i < limit; ++i) {
            const unsigned char c = bytes[off + i];
            line.push_back(c >= 32 && c < 127 ? static_cast<char>(c) : '.');
        }
        line += "\n";
        out += line;
    }
    return out;
}

std::filesystem::path resolve_inspect_path(const std::string& raw, const mcp::ServerContext& ctx) {
    std::filesystem::path candidate = platform::path_from_utf8(raw);
    if (raw.size() >= 2 && raw[0] == '~' && (raw[1] == '/' || raw[1] == '\\')) {
        candidate = platform::home_dir() / platform::path_from_utf8(raw.substr(2));
    }
    // Resolve the workspace boundary BEFORE joining relative candidates: when
    // VIBEZOO_WORKSPACE_ROOT is set, avoid passing ctx.workspace_root (which may
    // be an external cwd) as a target_path hint.
    const std::optional<std::string> env_ws = platform::getenv_utf8("VIBEZOO_WORKSPACE_ROOT");
    const std::optional<std::string> ws_hint =
        (env_ws && !env_ws->empty())
            ? std::optional<std::string>(std::nullopt)
            : (ctx.workspace_root.empty() ? std::nullopt
                                          : std::optional<std::string>(ctx.workspace_root));
    const std::filesystem::path workspace = resolve_workspace_root(ws_hint);
    if (candidate.is_relative()) candidate = workspace / candidate;
    const std::vector<std::filesystem::path> roots = {
        workspace, storage::ipc::uploads_dir(ctx.workspace_root),
        storage::ipc::whiteboard_dir(ctx.workspace_root),
        platform::vibezoo_home() / ".vibezoo-cache"};
    std::string last_error = "path escapes the workspace root";
    for (const std::filesystem::path& root : roots) {
        try {
            return confine_to_directory(root, candidate);
        } catch (const mcp::ToolError& e) {
            last_error = e.what();
        }
    }
    throw mcp::ToolError("file_path rejected: " + last_error + " (" + raw + ")");
}

bool is_valid_ocr_lang(const std::string& lang) {
    if (lang.empty() || lang.size() > 64) return false;
    const auto alnum = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    if (!alnum(lang[0])) return false;
    for (std::size_t i = 1; i < lang.size(); ++i) {
        const char c = lang[i];
        if (!(alnum(c) || c == '_' || c == '+' || c == '-')) return false;
    }
    return true;
}

struct UploadRow {
    std::string name;
    std::string path;
    std::string mime;
    std::int64_t size = -1;
    std::int64_t timestamp = 0;
    bool exists = false;
};

// Escapes Markdown table cell content: pipes and backticks get a backslash
// escape, CR/LF become spaces so a hostile filename cannot split the table.
std::string markdown_cell_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char c : s) {
        if (c == '|') {
            out += "\\|";
        } else if (c == '`') {
            out += "\\`";
        } else if (c == '\r') {
            continue;
        } else if (c == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

UploadRow row_from_record(const storage::ipc::UploadRecord& record) {
    UploadRow row;
    row.path = record.file_path;
    row.name = record.file_name.empty()
                   ? path_to_utf8(platform::path_from_utf8(record.file_path).filename())
                   : record.file_name;
    if (record.size) row.size = *record.size;
    if (record.mime_type) row.mime = *record.mime_type;
    row.timestamp = record.timestamp;
    std::error_code ec;
    row.exists = !record.file_path.empty() &&
                 std::filesystem::exists(platform::path_from_utf8(record.file_path), ec);
    return row;
}

std::vector<UploadRow> scan_upload_dirs(const std::filesystem::path& root) {
    std::vector<UploadRow> rows;
    std::error_code ec;
    std::filesystem::directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    if (ec) return rows;
    for (const auto& entry : it) {
        std::error_code dir_ec;
        if (!entry.is_directory(dir_ec)) continue;
        const std::string dir_name = path_to_utf8(entry.path().filename());
        if (dir_name.size() != 10 || dir_name[4] != '-' || dir_name[7] != '-') continue;
        std::error_code file_ec;
        for (const auto& file :
             std::filesystem::directory_iterator(
                 entry.path(), std::filesystem::directory_options::skip_permission_denied,
                 file_ec)) {
            std::error_code fec;
            if (!file.is_regular_file(fec)) continue;
            UploadRow row;
            row.path = path_to_utf8(file.path());
            row.name = path_to_utf8(file.path().filename());
            const auto size = file.file_size(fec);
            if (!fec) row.size = static_cast<std::int64_t>(size);
            row.timestamp = mtime_ms(file.path());
            row.mime = mime_for_ext(to_lower(platform::path_to_utf8(file.path().extension())));
            row.exists = true;
            rows.push_back(std::move(row));
        }
    }
    std::sort(rows.begin(), rows.end(),
              [](const UploadRow& a, const UploadRow& b) { return a.timestamp > b.timestamp; });
    if (rows.size() > 20) rows.resize(20);
    return rows;
}

mcp::ToolResult list_uploads(const std::string& workspace_root) {
    std::string md = "### Uploaded Files\n";
    std::vector<UploadRow> rows;
    std::string source_note;

    if (const auto session = storage::ipc::read_dz_session(workspace_root); session) {
        md += format_str("- Session started: %s (%lld ms)\n",
                         format_time_utc(session->started_at).c_str(),
                         static_cast<long long>(session->started_at));
        md += "- Session action: " + session->action + "\n";
        md += format_str("- History entries: %zu\n", session->history.size());
        for (const auto& record : session->history) rows.push_back(row_from_record(record));
        if (rows.empty() && session->last_upload) rows.push_back(row_from_record(*session->last_upload));
        if (!rows.empty()) source_note = "dz_session.json";
    }
    if (rows.empty()) {
        if (const auto latest = storage::ipc::read_latest_upload(workspace_root); latest) {
            rows.push_back(row_from_record(*latest));
            source_note = "latest.json";
        }
    }
    if (rows.empty()) {
        rows = scan_upload_dirs(storage::ipc::uploads_dir(workspace_root));
        if (!rows.empty()) source_note = "workspace uploads/<date>/ folder scan";
    }
    if (rows.empty()) {
        md += "- No uploaded files found (checked dz_session.json, latest.json and date "
              "folders under the workspace uploads dir).\n";
        return text_result(md);
    }
    md += "- Source: " + source_note + "\n";
    md += format_str("- Files: %zu\n\n", rows.size());
    md += "| # | File | Size | Type | Uploaded | Path |\n|---|---|---|---|---|---|\n";
    int index = 0;
    int missing = 0;
    for (const UploadRow& row : rows) {
        ++index;
        if (!row.exists) ++missing;
        md += format_str("| %d | %s | %s | %s | %s | %s |\n", index,
                         markdown_cell_escape(row.name).c_str(),
                         format_size(row.size).c_str(),
                         markdown_cell_escape(row.mime.empty() ? "(unknown)" : row.mime).c_str(),
                         format_time_utc(row.timestamp).c_str(),
                         markdown_cell_escape(row.path).c_str());
    }
    if (missing > 0) md += format_str("\n- Missing on disk: %d of %zu\n", missing, rows.size());
    md += "\n- Next: vz_inspect_file(action=\"analyze\", file_path=\"<Path>\", track_dropzone=true)\n";
    return text_result(md);
}

void record_dropzone(const std::filesystem::path& path, std::int64_t size,
                     const std::string& mime, const std::string& workspace_root) {
    storage::ipc::UploadRecord record;
    record.file_path = path_to_utf8(path);
    record.file_name = path_to_utf8(path.filename());
    record.size = size;
    if (!mime.empty()) record.mime_type = mime;
    record.timestamp = platform::now_epoch_ms();

    storage::ipc::update_dz_session(workspace_root, [&](storage::ipc::DzSession& session) {
        if (session.started_at <= 0) session.started_at = record.timestamp;
        session.action = "upload";
        session.last_upload = record;
        session.history.insert(session.history.begin(), record);
    });
    storage::ipc::write_latest_upload(record, workspace_root);
}

mcp::ToolResult analyze_image(const std::filesystem::path& path, const std::string& file_name,
                              std::uintmax_t file_size, const json& args, std::string& md) {
    if (file_size > vision::kMaxImageBytes) {
        return error_result(format_str(
            "vz_inspect_file(analyze): image is %llu bytes and exceeds the 50 MiB read cap",
            static_cast<unsigned long long>(file_size)));
    }
    const auto bytes = platform::read_file_bytes(path, vision::kMaxImageBytes);
    if (!bytes) return error_result("vz_inspect_file(analyze): failed to read image bytes");
    const vision::ImageProbe probe = vision::probe_image_bytes(bytes->data(), bytes->size());
    if (!probe.ok) {
        if (probe.code == "webp_unsupported") {
            // Valid WebP but no decoder is linked in: give the actionable
            // message and honor include_image=true with the original bytes.
            std::string msg = "vz_inspect_file(analyze): " + probe.error;
            mcp::ToolResult result = error_result(msg);
            if (arg_bool(args, "include_image", true)) {
                const std::string encoded =
                    crypto::base64_encode(bytes->data(), bytes->size());
                if (msg.size() + encoded.size() + 1024 <= mcp::kMaxResponseBytes) {
                    msg += "\n- Note: SSA/OCR unavailable for WebP; attached inline original WebP\n";
                    msg += format_str(
                        "- Inline image: attached original WebP (%zu bytes, image/webp)\n",
                        bytes->size());
                    result.is_error = false;
                    result.image_base64 = encoded;
                    result.image_mime = "image/webp";
                } else {
                    msg += "\n- Inline image omitted: response would exceed the 4 MiB MCP cap\n";
                }
            } else {
                msg += "\n- Inline image: omitted (include_image=false)\n";
            }
            result.text = msg;
            return result;
        }
        return error_result("vz_inspect_file(analyze): image rejected by the pre-decode guard: " +
                            probe.error);
    }

    // Decode once: the pixel buffer feeds both SSA analysis and the inline
    // thumbnail (a second full decode doubled peak memory on 50 MP inputs).
    std::string decode_error;
    const std::optional<vision::RgbImage> rgb =
        vision::decode_rgb(bytes->data(), bytes->size(), &decode_error);
    if (!rgb) {
        return error_result("vz_inspect_file(analyze): image decode failed: " + decode_error);
    }
    vision::SsaOptions ssa_options;
    ssa_options.detail = arg_string(args, "detail", "auto");
    ssa_options.file_name = file_name;
    ssa_options.file_size = static_cast<std::size_t>(file_size);
    const vision::SsaResult ssa = vision::analyze_ssa_v3(*rgb, ssa_options);
    if (!ssa.ok) {
        return error_result("vz_inspect_file(analyze): SSA analysis failed: " + ssa.error);
    }
    md += "\n" + ssa.markdown;

    if (arg_bool(args, "ocr", true)) {
        std::string lang;
        try {
            lang = resolve_ocr_lang(arg_string(args, "ocr_lang", "auto"), path);
        } catch (const mcp::ToolError& e) {
            return error_result(std::string("vz_inspect_file(analyze): ") + e.what());
        }
        const vision::OcrResult ocr = vision::run_ocr(path, lang);
        if (ocr.available) {
            md += "\n### OCR Text Extraction\n";
            if (ocr.ok && !ocr.text.empty()) {
                md += "- Engine: tesseract\n";
                md += "- Language: " + ocr.language + "\n";
                md += format_str("- Words: %d\n- Lines: %d\n\n", ocr.word_count, ocr.line_count);
                md += wrap_untrusted_content(
                          "ocr", md_code_block("text", truncate_utf8(ocr.text, 4000))) +
                      "\n";
            } else if (ocr.ok) {
                md += "- No text detected in image.\n";
            } else {
                md += "- OCR failed: " + ocr.error + "\n";
            }
        } else {
            md += "- OCR skipped: " + ocr.error + "\n";
        }
    }

    mcp::ToolResult result = text_result(md);
    if (arg_bool(args, "include_image", true)) {
        const vision::RgbImage& decoded = *rgb;
        const int max_edge = std::max(decoded.width, decoded.height);
        vision::RgbImage resized;
        const vision::RgbImage* source = &decoded;
        if (max_edge > 1280) {
            const double factor = 1280.0 / static_cast<double>(max_edge);
            const auto scaled_dim = [&factor](int v) {
                const long long n = std::llround(static_cast<double>(v) * factor);
                if (n < 1) return 1;
                if (n > 1280) return 1280;
                return static_cast<int>(n);
            };
            resized = vision::resize_rgb(decoded, scaled_dim(decoded.width),
                                         scaled_dim(decoded.height));
            if (resized.valid()) source = &resized;
        }
        std::vector<std::uint8_t> jpeg;
        if (vision::encode_jpeg(*source, 82, jpeg) && !jpeg.empty()) {
            std::string encoded = crypto::base64_encode(jpeg.data(), jpeg.size());
            if (md.size() + encoded.size() + 1024 <= mcp::kMaxResponseBytes) {
                md += format_str("\n- Inline image: attached (%dx%d JPEG, %zu bytes, q82)\n",
                                 source->width, source->height, jpeg.size());
                result.image_base64 = std::move(encoded);
                result.image_mime = "image/jpeg";
            } else {
                md += "\n- Inline image omitted: response would exceed the 4 MiB MCP cap\n";
            }
        } else {
            md += "\n- Inline image omitted: JPEG encode failed\n";
        }
    }
    result.text = md;
    return result;
}

mcp::ToolResult analyze_file(const json& args, mcp::ServerContext& ctx) {
    const std::string raw_path = arg_string(args, "file_path");
    if (raw_path.empty()) {
        return error_result("vz_inspect_file(analyze): 'file_path' is required");
    }
    const std::filesystem::path path = resolve_inspect_path(raw_path, ctx);
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return error_result("vz_inspect_file(analyze): file not found: " + path_to_utf8(path));
    }
    if (!std::filesystem::is_regular_file(path, ec)) {
        return error_result("vz_inspect_file(analyze): not a regular file: " + path_to_utf8(path));
    }
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    const std::int64_t size_i64 = ec ? -1 : static_cast<std::int64_t>(size);
    const std::string ext = to_lower(platform::path_to_utf8(path.extension()));
    const std::string category = category_for(path, ext);
    const std::string file_name = path_to_utf8(path.filename());
    const std::string mime = mime_for_ext(ext);

    if (arg_bool(args, "track_dropzone", false)) {
        record_dropzone(path, size_i64, mime, ctx.workspace_root);
    }

    std::string md = "## File Analysis: " + file_name + "\n";
    md += format_str("- Type: %s (%s)\n", category.c_str(),
                     ext.empty() ? "(no extension)" : ext.c_str());
    md += format_str("- Size: %s (%llu bytes)\n", format_size(size_i64).c_str(),
                     static_cast<unsigned long long>(ec ? 0 : size));
    md += "- Path: `" + path_to_utf8(path) + "`\n";
    md += "- Modified: " + format_time_utc(mtime_ms(path)) + "\n";
    if (arg_bool(args, "track_dropzone", false)) {
        md += "- Dropzone tracking: recorded in the workspace dz_session.json and "
              "latest.json\n";
    }

    if (category == "image") {
        return analyze_image(path, file_name, ec ? 0 : size, args, md);
    }
    if (category == "docx") {
        const vision::DocExtractResult doc = vision::extract_docx(path);
        if (!doc.ok) {
            return error_result("vz_inspect_file(analyze): DOCX extraction failed: " + doc.error);
        }
        md += format_str("\n### DOCX Content\n- Paragraphs: %d\n- Tables: %d\n\n", doc.paragraphs,
                         doc.tables);
        if (doc.text.empty()) {
            md += "- No text content found in word/document.xml\n";
        } else {
            md += wrap_untrusted_content(
                      "docx", md_code_block("text", truncate_to_tokens(doc.text, 6000))) +
                  "\n";
        }
        return text_result(md);
    }
    if (category == "pdf") {
        const vision::DocExtractResult doc = vision::extract_pdf(path);
        if (!doc.ok) {
            return error_result(
                "\n### PDF Content\n- Text extraction failed: " + doc.error +
                "\n- Guidance: install Poppler and add pdftotext to PATH (or set "
                "inspect.pdftotext_path to an absolute executable path in config.json), make "
                "sure the PDF is not encrypted or corrupt, then retry.\n");
        }
        md += format_str("\n### PDF Content (%d page(s))\n", doc.pages);
        if (doc.text.empty()) {
            md += "- No extractable text (scanned PDF or empty document)\n";
        } else {
            md += "\n" +
                  wrap_untrusted_content(
                      "pdf", md_code_block("text", truncate_to_tokens(doc.text, 6000))) +
                  "\n";
        }
        return text_result(md);
    }
    if (category == "text" || category == "code") {
        const auto bytes = platform::read_file_bytes(path, 16u * 1024u * 1024u);
        if (!bytes) {
            md += "\n- Content unreadable or larger than the 16 MiB text cap\n";
            return text_result(md);
        }
        const vision::TextDecodeResult decoded =
            vision::decode_text_bytes(bytes->data(), bytes->size());
        if (!decoded.ok) {
            md += "\n- Text decoding failed\n";
            return text_result(md);
        }
        const std::string lang = ext.empty() ? std::string() : ext.substr(1);
        md += "- Encoding: " + decoded.encoding + "\n";
        md += format_str("- Tokens (est.): %zu\n\n", estimate_tokens(decoded.text));
        md += wrap_untrusted_content(
                  "file_text", md_code_block(lang, truncate_to_tokens(decoded.text, 4000))) +
              "\n";
        return text_result(md);
    }
    const auto bytes = platform::read_file_bytes(path, 4096);
    if (bytes && !bytes->empty()) {
        md += "\n#### Hex Preview (first 256 bytes)\n";
        md += md_code_block("", hex_preview(*bytes, 256));
    } else {
        md += "\n- Binary file (no preview available)\n";
    }
    return text_result(md);
}

}  // namespace

std::string resolve_ocr_lang(const std::string& requested, const std::filesystem::path& file) {
    if (!requested.empty() && requested != "auto") {
        if (!is_valid_ocr_lang(requested)) {
            throw mcp::ToolError("invalid ocr_lang: '" + requested +
                                 "' (allowed: 1..64 chars of [A-Za-z0-9_+-], starting alphanumeric)");
        }
        return requested;
    }
    const std::string configured = settings::instance().inspect.ocr_lang_default;
    if (!configured.empty() && configured != "auto") {
        if (!is_valid_ocr_lang(configured)) {
            throw mcp::ToolError("invalid ocr_lang (inspect.ocr_lang_default): '" + configured +
                                 "'");
        }
        return configured;
    }
    const std::string name = to_lower(path_to_utf8(file.filename()));
    static const char* const kKor[] = {"kor", "korean", "ko_", "hangul"};
    static const char* const kChi[] = {"chi", "chinese", "zh_", "cn_"};
    static const char* const kJpn[] = {"jpn", "japanese", "ja_", "jp_"};
    for (const char* k : kKor) {
        if (name.find(k) != std::string::npos) return "kor";
    }
    for (const char* k : kChi) {
        if (name.find(k) != std::string::npos) return "chi_sim";
    }
    for (const char* k : kJpn) {
        if (name.find(k) != std::string::npos) return "jpn";
    }
    return "eng";
}

mcp::ToolResult handle_inspect_file(const json& args, mcp::ServerContext& ctx) {
    const std::string action = arg_string(args, "action");
    if (action == "list_uploads") return list_uploads(ctx.workspace_root);
    if (action == "analyze") return analyze_file(args, ctx);
    return error_result("vz_inspect_file: unknown action '" + action +
                        "' (use list_uploads|analyze)");
}

namespace {

[[maybe_unused]] const bool kInspectFileRegistered =
    mcp::ToolRegistry::instance().add("vz_inspect_file", &handle_inspect_file);

}  // namespace

}  // namespace vibezoo::tools
