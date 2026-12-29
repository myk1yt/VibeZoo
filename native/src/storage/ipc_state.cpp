// VibeZoo native -- typed atomic IPC readers/writers (blueprint §8.2).
#include "storage/ipc_state.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <ctime>
#include <limits>
#include <sstream>

#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"

#include "mcp/mcp_stdio.hpp"
#include "storage/error_registry.hpp"

namespace vibezoo::storage::ipc {

namespace {

std::filesystem::path home_file(std::wstring_view name) {
    return platform::home_dir() / name;
}

// Tolerant string getter: a missing key or a non-string value (null, number,
// object) yields the default instead of throwing json::type_error.
std::string json_string_or(const ordered_json& j, const char* key,
                           std::string_view fallback = {}) {
    if (!j.is_object()) return std::string(fallback);
    const auto it = j.find(key);
    if (it != j.end() && it->is_string()) return it->get<std::string>();
    return std::string(fallback);
}

// Per-workspace IPC directory. The key must match the extension's
// workspaceKey() exactly: lowercase, backslashes, no trailing separator.
std::filesystem::path workspace_ipc_dir(const std::string& workspace_root) {
    std::string norm = workspace_root;
    std::replace(norm.begin(), norm.end(), '/', '\\');
    while (!norm.empty() && norm.back() == '\\') norm.pop_back();
    std::transform(norm.begin(), norm.end(), norm.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::vector<std::uint8_t> digest =
        crypto::sha256(reinterpret_cast<const std::uint8_t*>(norm.data()), norm.size());
    const std::string key = crypto::hex_encode(digest.data(), 8);  // 16 hex chars
    return platform::vibezoo_home() / L"workspaces" / platform::path_from_utf8(key);
}

std::int64_t now_ms() { return platform::now_epoch_ms(); }

ordered_json upload_to_json(const UploadRecord& u) {
    ordered_json j = ordered_json::object();
    j["file_path"] = u.file_path;
    j["file_name"] = u.file_name;
    if (u.size) j["size"] = *u.size;
    if (u.mime_type) j["mime_type"] = *u.mime_type;
    j["timestamp"] = u.timestamp;
    return j;
}

UploadRecord upload_from_json(const ordered_json& j) {
    UploadRecord u;
    if (!j.is_object()) return u;
    u.file_path = json_string_or(j, "file_path");
    u.file_name = json_string_or(j, "file_name");
    if (const auto it = j.find("size"); it != j.end() && it->is_number()) {
        u.size = it->get<std::int64_t>();
    }
    if (const auto it = j.find("mime_type"); it != j.end() && it->is_string()) {
        u.mime_type = it->get<std::string>();
    }
    u.timestamp = 0;
    if (const auto it = j.find("timestamp"); it != j.end()) {
        u.timestamp = coerce_timestamp_ms(*it);
    }
    return u;
}

}  // namespace

// ---------------------------------------------------------------------------
std::optional<ordered_json> read_json_file(const std::filesystem::path& path) {
    const auto text = platform::read_file_text(path, 64 * 1024 * 1024);
    if (!text) return std::nullopt;
    // A hostile IPC file must not build a DOM whose recursive destructor
    // overflows the stack (dump/parse are iterative, destruction is not).
    if (!mcp::json_nesting_within(*text, mcp::kMaxFrameDepth)) return std::nullopt;
    ordered_json j = ordered_json::parse(*text, nullptr, false);
    if (j.is_discarded()) return std::nullopt;
    return j;
}

bool write_json_file(const std::filesystem::path& path, const ordered_json& j) {
    return platform::atomic_write_text(path,
                                       j.dump(-1, ' ', false, ordered_json::error_handler_t::replace));
}

namespace {

// Parses the optional fractional seconds of an ISO-8601 timestamp, capped to
// the digits actually present (a fraction is ms truncated; "12:00:00.5Z" is
// 500 ms, not 'Z'-'0' garbage). `pos` points at the '.'.
std::int64_t parse_fraction_ms(const std::string& s, std::size_t pos) {
    if (pos >= s.size() || s[pos] != '.') return 0;
    std::int64_t ms = 0;
    int digits = 0;
    for (std::size_t i = pos + 1; i < s.size() && digits < 3; ++i) {
        const char c = s[i];
        if (c < '0' || c > '9') break;
        ms = ms * 10 + (c - '0');
        ++digits;
    }
    while (digits < 3) {
        ms *= 10;
        ++digits;
    }
    return ms;
}

}  // namespace

std::int64_t coerce_timestamp_ms(const ordered_json& j) {
    if (j.is_number_integer() || j.is_number_unsigned()) {
        std::int64_t v = 0;
        if (j.is_number_unsigned()) {
            const auto u = j.get<std::uint64_t>();
            v = u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
                    ? std::numeric_limits<std::int64_t>::max()
                    : static_cast<std::int64_t>(u);
        } else {
            v = j.get<std::int64_t>();
        }
        if (v > 0 && v < 100000000000LL) return v * 1000;  // legacy epoch-seconds
        return v;
    }
    if (j.is_number_float()) {
        const double d = j.get<double>();
        if (!std::isfinite(d)) return 0;
        // [INT64_MIN, INT64_MAX] as doubles: INT64_MAX rounds up to 2^63, so
        // the upper bound must be exclusive.
        constexpr double kMinInt64 = -9223372036854775808.0;
        constexpr double kMaxInt64Exclusive = 9223372036854775808.0;
        if (d < kMinInt64 || d >= kMaxInt64Exclusive) return 0;
        // Float epoch-seconds (< 1e11) carry a fractional part; keep the
        // fraction as milliseconds instead of truncating to integer seconds.
        if (d > 0.0 && d < 1.0e11) {
            return static_cast<std::int64_t>(std::llround(d * 1000.0));
        }
        return static_cast<std::int64_t>(d);  // already ms
    }
    if (j.is_string()) {
        // legacy ISO-8601 strings ("2026-12-28T12:34:56[.sss][Z|+HH:MM|-HH:MM]")
        const std::string s = j.get<std::string>();
        std::tm tm{};
        std::istringstream in(s);
        in >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
        if (in.fail()) return 0;
        std::time_t t;
#ifdef _WIN32
        t = _mkgmtime(&tm);
#else
        t = timegm(&tm);
#endif
        if (t == static_cast<std::time_t>(-1)) return 0;
        std::int64_t ms = static_cast<std::int64_t>(t) * 1000;
        std::size_t pos = static_cast<std::size_t>(in.tellg());
        if (pos == static_cast<std::size_t>(-1) || pos > s.size()) {
            const std::size_t fixed = s.find('T');
            pos = fixed == std::string::npos ? 0 : std::min(s.size(), fixed + 9);
        }
        ms += parse_fraction_ms(s, pos);
        // Explicit UTC offset after the time/fraction ("+09:00" / "-0500"):
        // the wall-clock time is already parsed as UTC, so subtract the offset
        // to obtain the true UTC instant.
        for (std::size_t i = pos; i < s.size(); ++i) {
            const char c = s[i];
            if (c != '+' && c != '-') continue;
            int oh = 0;
            int om = 0;
            const std::size_t digits = i + 1;
            if (digits + 1 >= s.size()) break;
            if (s[digits] < '0' || s[digits] > '9' || s[digits + 1] < '0' || s[digits + 1] > '9') break;
            oh = (s[digits] - '0') * 10 + (s[digits + 1] - '0');
            std::size_t jpos = digits + 2;
            if (jpos < s.size() && s[jpos] == ':') ++jpos;
            if (jpos + 1 < s.size() && s[jpos] >= '0' && s[jpos] <= '9' &&
                s[jpos + 1] >= '0' && s[jpos + 1] <= '9') {
                om = (s[jpos] - '0') * 10 + (s[jpos + 1] - '0');
            }
            const std::int64_t offset_ms = (static_cast<std::int64_t>(oh) * 60 + om) * 60000;
            ms -= (c == '+') ? offset_ms : -offset_ms;
            break;
        }
        return ms;
    }
    return 0;
}

// ---------------------------------------------------------------------------
std::string workspace_key(const std::string& workspace_root) {
    if (workspace_root.empty()) return {};
    std::string norm = workspace_root;
    std::replace(norm.begin(), norm.end(), '/', '\\');
    while (!norm.empty() && norm.back() == '\\') norm.pop_back();
    std::transform(norm.begin(), norm.end(), norm.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::vector<std::uint8_t> digest =
        crypto::sha256(reinterpret_cast<const std::uint8_t*>(norm.data()), norm.size());
    return crypto::hex_encode(digest.data(), 8);  // 16 hex chars
}

std::filesystem::path whiteboard_path(const std::string& workspace_root) {
    if (workspace_root.empty()) return home_file(L".vibezoo-whiteboard.json");
    return workspace_ipc_dir(workspace_root) / L"whiteboard.json";
}

std::filesystem::path whiteboard_dir(const std::string& workspace_root) {
    if (workspace_root.empty()) return platform::vibezoo_home() / L"whiteboard";
    return workspace_ipc_dir(workspace_root) / L"whiteboard";
}

bool write_whiteboard_canvas(const WhiteboardCanvas& canvas,
                             const std::string& workspace_root) {
    ordered_json j = ordered_json::object();
    j["_source"] = canvas.source.empty() ? "mcp" : canvas.source;
    j["version"] = 1;
    j["timestamp"] = canvas.timestamp > 0 ? canvas.timestamp : now_ms();
    ordered_json cmds = ordered_json::array();
    for (const DrawCommand& c : canvas.commands) {
        ordered_json item = ordered_json::object();
        item["type"] = c.type;
        item["props"] = c.props.is_object() ? c.props : ordered_json::object();
        cmds.push_back(item);
    }
    j["commands"] = cmds;
    return write_json_file(whiteboard_path(workspace_root), j);
}

bool write_whiteboard_screenshot(const WhiteboardScreenshot& shot,
                                 const std::string& workspace_root) {
    ordered_json j = ordered_json::object();
    j["_source"] = "mcp";
    j["version"] = 1;
    j["timestamp"] = shot.timestamp > 0 ? shot.timestamp : now_ms();
    j["type"] = "screenshot";
    // The raster lives in its own field alongside the vector state: a capture
    // must never drop the commands written by draw.
    if (const auto existing = read_whiteboard(workspace_root);
        existing && existing->is_object()) {
        if (const auto it = existing->find("commands"); it != existing->end() && it->is_array()) {
            j["commands"] = *it;
        }
    }
    j["raster_base64"] = shot.image_base64;
    j["image"] = "data:image/png;base64," + shot.image_base64;
    j["width"] = shot.width;
    j["height"] = shot.height;
    return write_json_file(whiteboard_path(workspace_root), j);
}

std::optional<ordered_json> read_whiteboard(const std::string& workspace_root) {
    return read_json_file(whiteboard_path(workspace_root));
}

// ---------------------------------------------------------------------------
std::filesystem::path whiteboard_action_path(const std::string& workspace_root) {
    if (workspace_root.empty()) return home_file(L".vibezoo-whiteboard-action.json");
    return workspace_ipc_dir(workspace_root) / L"whiteboard-action.json";
}
std::filesystem::path ui_action_path(const std::string& workspace_root) {
    if (workspace_root.empty()) return home_file(L".vibezoo-ui-action.json");
    return workspace_ipc_dir(workspace_root) / L"ui-action.json";
}
std::filesystem::path dropzone_action_path(const std::string& workspace_root) {
    if (workspace_root.empty()) return home_file(L".vibezoo-dropzone-action.json");
    return workspace_ipc_dir(workspace_root) / L"dropzone-action.json";
}

bool write_action(const std::filesystem::path& path, const ActionMessage& msg) {
    ordered_json j = ordered_json::object();
    j["action"] = msg.action;
    j["title"] = msg.title;
    if (msg.message) j["message"] = *msg.message;
    if (msg.framework) j["framework"] = *msg.framework;
    if (msg.code) j["code"] = *msg.code;
    j["timestamp"] = msg.timestamp > 0 ? msg.timestamp : now_ms();
    return write_json_file(path, j);
}

// ---------------------------------------------------------------------------
std::filesystem::path uploads_dir(const std::string& workspace_root) {
    if (workspace_root.empty()) return home_file(L".vibezoo-uploads");
    return workspace_ipc_dir(workspace_root) / L"uploads";
}
std::filesystem::path dz_session_path(const std::string& workspace_root) {
    return uploads_dir(workspace_root) / L"dz_session.json";
}
std::filesystem::path latest_upload_path(const std::string& workspace_root) {
    return uploads_dir(workspace_root) / L"latest.json";
}

bool write_dz_session(const DzSession& session, const std::string& workspace_root) {
    constexpr std::size_t kMaxHistory = 10;
    ordered_json j = ordered_json::object();
    j["started_at"] = session.started_at > 0 ? session.started_at : now_ms();
    j["action"] = session.action;
    if (session.last_upload) j["last_upload"] = upload_to_json(*session.last_upload);
    ordered_json history = ordered_json::array();
    std::size_t kept = 0;
    for (const UploadRecord& u : session.history) {
        if (kept >= kMaxHistory) break;
        history.push_back(upload_to_json(u));
        ++kept;
    }
    j["history"] = history;
    return write_json_file(dz_session_path(workspace_root), j);
}

bool update_dz_session(const std::string& workspace_root,
                       const std::function<void(DzSession&)>& mutate) {
    const std::filesystem::path path = dz_session_path(workspace_root);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path lock_path = path;
    lock_path += L".lock";
    platform::FileLock lock(lock_path, 500);
    DzSession session;
    if (const auto existing = read_dz_session(workspace_root); existing) session = *existing;
    if (mutate) mutate(session);
    return write_dz_session(session, workspace_root);
}

bool write_latest_upload(const UploadRecord& record, const std::string& workspace_root) {
    return write_json_file(latest_upload_path(workspace_root), upload_to_json(record));
}

std::optional<DzSession> read_dz_session(const std::string& workspace_root) {
    const auto j = read_json_file(dz_session_path(workspace_root));
    if (!j || !j->is_object()) return std::nullopt;
    DzSession s;
    if (const auto it = j->find("started_at"); it != j->end()) {
        s.started_at = coerce_timestamp_ms(*it);
    }
    s.action = json_string_or(*j, "action", "dropzone_open");
    if (const auto it = j->find("last_upload"); it != j->end() && it->is_object()) {
        s.last_upload = upload_from_json(*it);
    }
    if (const auto it = j->find("history"); it != j->end() && it->is_array()) {
        for (const auto& e : *it) s.history.push_back(upload_from_json(e));
    }
    return s;
}

std::optional<UploadRecord> read_latest_upload(const std::string& workspace_root) {
    const auto j = read_json_file(latest_upload_path(workspace_root));
    if (!j || !j->is_object()) return std::nullopt;
    return upload_from_json(*j);
}

// ---------------------------------------------------------------------------
std::filesystem::path error_registry_path() {
    return ErrorRegistry::instance().registry_path();
}

}  // namespace vibezoo::storage::ipc
