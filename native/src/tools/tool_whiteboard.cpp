// VibeZoo native -- vz_whiteboard: Fabric.js draw IPC, read with top-level prop
// fallback for all 9 types, and screen/dropzone/file capture (blueprint §5.1 #4, §8.2).
#include "tools/tool_whiteboard.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "mcp/tool_schemas.hpp"
#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"
#include "settings.hpp"
#include "storage/ipc_state.hpp"
#include "tools/tool_common.hpp"
#include "vision/ocr_engine.hpp"
#include "vision/ssa_engine.hpp"

namespace vibezoo::tools {
namespace {

using json = mcp::json;
using ordered_json = storage::ipc::ordered_json;

constexpr std::size_t kMaxDrawCommands = 1000;
// Inline image budget: base64 payloads above 3.5 MiB are dropped from the
// read response (the MCP envelope itself is capped at 4 MiB / Zoo Code 10 MiB).
constexpr std::size_t kMaxInlineImageBase64Bytes = 3584 * 1024;
// Screen capture PNG cap: keeps base64-encoded whiteboard.json within the
// extension's 16 MiB+ read budget (matches platform_win32.cpp).
constexpr std::size_t kMaxWhiteboardCapturePngBytes = 16u * 1024u * 1024u;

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

std::string format_time_utc(std::int64_t epoch_ms) {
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

std::string fmt_num(double v) {
    if (std::fabs(v - std::round(v)) < 1e-6) return format_str("%.0f", v);
    return format_str("%.1f", v);
}

const ordered_json* field_ptr(const ordered_json& cmd, const ordered_json* props, const char* key) {
    if (props != nullptr) {
        const auto it = props->find(key);
        if (it != props->end() && !it->is_null()) return &*it;
    }
    const auto it = cmd.find(key);
    if (it != cmd.end() && !it->is_null()) return &*it;
    return nullptr;
}

double number_field(const ordered_json& cmd, const ordered_json* props, const char* key,
                    double def) {
    const ordered_json* p = field_ptr(cmd, props, key);
    if (p == nullptr) return def;
    if (p->is_number()) return p->get<double>();
    if (p->is_string()) {
        const std::string s = p->get<std::string>();
        if (s.empty()) return def;
        char* end = nullptr;
        const double v = std::strtod(s.c_str(), &end);
        if (end != nullptr && *end == '\0' && std::isfinite(v)) return v;
    }
    return def;
}

std::string string_field(const ordered_json& cmd, const ordered_json* props, const char* key) {
    const ordered_json* p = field_ptr(cmd, props, key);
    if (p == nullptr) return {};
    if (p->is_string()) return p->get<std::string>();
    return {};
}

// ---------------------------------------------------------------------------
// draw
// ---------------------------------------------------------------------------

const char* const kFabricTypes[] = {"polygon", "rect", "circle", "line",  "text",
                                    "arrow",   "freehand", "clear", "image"};

bool is_fabric_type(const std::string& type) {
    for (const char* t : kFabricTypes) {
        if (type == t) return true;
    }
    return false;
}

// True when uri is an inline base64 raster data URI accepted by the whiteboard
// webview: data:image/(png|jpeg|jpg|gif|bmp|webp);base64,<payload>.
// data:image/svg+xml is rejected (script/XSS vector in the webview).
bool is_allowed_image_data_uri(const std::string& uri) {
    constexpr std::size_t kPrefixLen = 11;  // "data:image/"
    if (uri.size() < kPrefixLen || uri.compare(0, kPrefixLen, "data:image/") != 0) return false;
    const std::size_t semi = uri.find(';', kPrefixLen);
    if (semi == std::string::npos) return false;
    const std::string subtype =
        to_lower(uri.substr(kPrefixLen, semi - kPrefixLen));
    const bool subtype_ok = subtype == "png" || subtype == "jpeg" || subtype == "jpg" ||
                            subtype == "gif" || subtype == "bmp" || subtype == "webp";
    if (!subtype_ok) return false;
    if (uri.compare(semi, 8, ";base64,") != 0) return false;
    const std::string_view payload(uri.data() + semi + 8, uri.size() - (semi + 8));
    std::size_t data_chars = 0;
    std::size_t pad_chars = 0;
    bool seen_pad = false;
    for (const char c : payload) {
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') continue;
        if (c == '=') {
            seen_pad = true;
            ++pad_chars;
            if (pad_chars > 2) return false;
            continue;
        }
        if (seen_pad) return false;
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '+' || c == '/';
        if (!ok) return false;
        ++data_chars;
    }
    return data_chars > 0;
}

std::string image_uri_error(const std::string& uri, std::size_t index) {
    if (uri.find("data:image/svg+xml") == std::string::npos &&
        uri.rfind("data:", 0) == 0) {
        return format_str(
            "vz_whiteboard(draw): command %zu image url/src must be "
            "data:image/(png|jpeg|jpg|gif|bmp|webp);base64,<payload>",
            index);
    }
    if (uri.find("svg+xml") != std::string::npos) {
        return format_str(
            "vz_whiteboard(draw): command %zu image data:image/svg+xml is rejected (inline SVG "
            "is an XSS vector); use a base64 raster image",
            index);
    }
    return format_str(
        "vz_whiteboard(draw): command %zu image url/src must be a "
        "data:image/(png|jpeg|jpg|gif|bmp|webp);base64, URI (external URLs are not fetched)",
        index);
}

// Per-type coordinate requirements: unknown types are rejected earlier, and a
// command without its defining geometry is an explicit error instead of a
// silently empty shape.
bool validate_geometry(const std::string& type, const ordered_json& props, std::size_t index,
                       std::string& error) {
    auto has_number = [&props](const char* key) {
        const auto it = props.find(key);
        return it != props.end() && it->is_number();
    };
    if (type == "rect") {
        for (const char* key : {"left", "top", "width", "height"}) {
            if (!has_number(key)) {
                error = format_str(
                    "vz_whiteboard(draw): command %zu rect is missing numeric '%s'", index, key);
                return false;
            }
        }
    } else if (type == "circle") {
        if (!has_number("radius") && !(has_number("width") && has_number("height"))) {
            error = format_str(
                "vz_whiteboard(draw): command %zu circle requires numeric 'radius' or "
                "'width'+'height'",
                index);
            return false;
        }
    } else if (type == "line" || type == "arrow") {
        for (const char* key : {"x1", "y1", "x2", "y2"}) {
            if (!has_number(key)) {
                error = format_str(
                    "vz_whiteboard(draw): command %zu %s is missing numeric '%s' "
                    "(requires x1,y1,x2,y2)",
                    index, type.c_str(), key);
                return false;
            }
        }
    } else if (type == "polygon" || type == "freehand") {
        const auto it = props.find("points");
        if (it == props.end() || !it->is_array() || it->empty()) {
            error = format_str(
                "vz_whiteboard(draw): command %zu %s requires a non-empty 'points' array%s", index,
                type.c_str(), type == "freehand" ? " (or legacy 'path')" : "");
            return false;
        }
    } else if (type == "text") {
        const auto it = props.find("text");
        if (it == props.end() || !it->is_string()) {
            error = format_str("vz_whiteboard(draw): command %zu text requires a string 'text'",
                               index);
            return false;
        }
    }
    return true;
}

bool validate_props(const ordered_json& props, std::size_t index, std::string& error) {
    static const char* const kNumberKeys[] = {"left",       "top",    "width",  "height",
                                              "radius",     "scaleX", "scaleY", "opacity",
                                              "strokeWidth", "fontSize", "angle", "x1",
                                              "y1",         "x2",     "y2",     "rx",
                                              "ry"};
    static const char* const kStringKeys[] = {"fill",         "stroke",    "text",   "fontFamily",
                                              "src",          "textAlign", "fontStyle",
                                              "strokeLineCap"};
    static const char* const kArrayKeys[] = {"points", "strokeDashArray", "objects"};
    for (auto it = props.begin(); it != props.end(); ++it) {
        const std::string& key = it.key();
        const ordered_json& value = it.value();
        for (const char* k : kNumberKeys) {
            if (key == k && !value.is_number()) {
                error = format_str(
                    "vz_whiteboard(draw): command %zu props.%s must be a number", index,
                    key.c_str());
                return false;
            }
        }
        for (const char* k : kStringKeys) {
            if (key == k && !value.is_string() && !value.is_null()) {
                error = format_str(
                    "vz_whiteboard(draw): command %zu props.%s must be a string", index,
                    key.c_str());
                return false;
            }
        }
        for (const char* k : kArrayKeys) {
            if (key == k && !value.is_array()) {
                error = format_str(
                    "vz_whiteboard(draw): command %zu props.%s must be an array", index,
                    key.c_str());
                return false;
            }
        }
    }
    return true;
}

mcp::ToolResult handle_draw(const json& args, const std::string& workspace_root) {
    const std::string commands_text = arg_string(args, "commands");
    if (commands_text.empty()) {
        return error_result(
            "vz_whiteboard(draw): 'commands' is required (JSON array of drawing commands)");
    }
    // The wire-level depth scan is string-aware and therefore blind to JSON
    // nested inside a string argument. A 20k-deep array here dies inside the
    // recursive dump() on the write path, so cap the payload before parsing.
    constexpr std::size_t kMaxCommandsDepth = 64;
    if (!mcp::json_nesting_within(commands_text, kMaxCommandsDepth)) {
        return error_result(format_str(
            "vz_whiteboard(draw): 'commands' nesting depth exceeds %zu", kMaxCommandsDepth));
    }
    const ordered_json parsed = ordered_json::parse(commands_text, nullptr, false);
    if (parsed.is_discarded()) {
        return error_result("vz_whiteboard(draw): 'commands' is not valid JSON");
    }
    if (!mcp::json_dom_depth_within(parsed, kMaxCommandsDepth)) {
        return error_result(format_str(
            "vz_whiteboard(draw): 'commands' nesting depth exceeds %zu", kMaxCommandsDepth));
    }
    if (!parsed.is_array()) {
        return error_result("vz_whiteboard(draw): 'commands' must be a JSON array");
    }
    if (parsed.size() > kMaxDrawCommands) {
        return error_result(format_str("vz_whiteboard(draw): too many commands (%zu > %zu)",
                                       parsed.size(), kMaxDrawCommands));
    }
    std::vector<storage::ipc::DrawCommand> commands;
    commands.reserve(parsed.size());
    std::map<std::string, int> type_counts;
    for (std::size_t i = 0; i < parsed.size(); ++i) {
        const ordered_json& item = parsed[i];
        if (!item.is_object()) {
            return error_result(
                format_str("vz_whiteboard(draw): command %zu must be an object", i));
        }
        const auto type_it = item.find("type");
        if (type_it == item.end() || !type_it->is_string()) {
            return error_result(
                format_str("vz_whiteboard(draw): command %zu is missing a string 'type'", i));
        }
        const std::string type = type_it->get<std::string>();
        if (!is_fabric_type(type)) {
            return error_result(format_str(
                "vz_whiteboard(draw): command %zu has unsupported type '%s' (allowed: polygon, "
                "rect, circle, line, text, arrow, freehand, clear, image)",
                i, type.c_str()));
        }
        ordered_json props = ordered_json::object();
        const auto props_it = item.find("props");
        if (props_it != item.end() && !props_it->is_null()) {
            if (!props_it->is_object()) {
                return error_result(
                    format_str("vz_whiteboard(draw): command %zu 'props' must be an object", i));
            }
            props = *props_it;
        }
        // Flat command objects ({type:"rect", left:0, top:0, ...}) are
        // normalized: every top-level key other than type/props is promoted
        // into props, so explicit zeros are kept. Nested props win on conflict.
        for (auto it = item.begin(); it != item.end(); ++it) {
            const std::string& key = it.key();
            if (key == "type" || key == "props") continue;
            if (props.contains(key)) continue;
            props[key] = it.value();
        }
        if (type == "freehand") {
            // Canonical point list is `points`; the legacy `path` alias is
            // promoted so one stored field reaches the webview.
            if (!props.contains("points")) {
                if (const auto path_it = props.find("path");
                    path_it != props.end() && !path_it->is_null()) {
                    props["points"] = *path_it;
                }
            }
            props.erase("path");
        } else if (type == "image") {
            // Images load in the VS Code webview; an external URL would turn a
            // draw command into a server-side fetch (SSRF read-oracle through
            // the raster readout). Every provided alias (url AND src) must be
            // an inline base64 raster data URI, then one canonical field
            // (`src`) is stored.
            const auto url_it = props.find("url");
            const auto src_it = props.find("src");
            const bool has_url = url_it != props.end() && !url_it->is_null();
            const bool has_src = src_it != props.end() && !src_it->is_null();
            if (!has_url && !has_src) {
                return error_result(format_str(
                    "vz_whiteboard(draw): command %zu image requires a 'url' or 'src' "
                    "data:image/(png|jpeg|jpg|gif|bmp|webp);base64, URI",
                    i));
            }
            auto check_uri = [&](bool present, const ordered_json& value) -> std::string {
                if (!present || value.is_null()) return {};
                if (!value.is_string()) {
                    return format_str(
                        "vz_whiteboard(draw): command %zu image url/src must be a string", i);
                }
                const std::string uri = value.get<std::string>();
                if (!is_allowed_image_data_uri(uri)) return image_uri_error(uri, i);
                return {};
            };
            if (const std::string err = check_uri(has_url, has_url ? *url_it : ordered_json());
                !err.empty()) {
                return error_result(err);
            }
            if (const std::string err = check_uri(has_src, has_src ? *src_it : ordered_json());
                !err.empty()) {
                return error_result(err);
            }
            const std::string canonical =
                has_url ? url_it->get<std::string>() : src_it->get<std::string>();
            props.erase("url");
            props["src"] = canonical;
        }
        std::string error;
        if (!validate_props(props, i, error)) return error_result(error);
        if (!validate_geometry(type, props, i, error)) return error_result(error);
        storage::ipc::DrawCommand command;
        command.type = type;
        command.props = std::move(props);
        commands.push_back(std::move(command));
        ++type_counts[type];
    }

    const std::size_t count = commands.size();
    storage::ipc::WhiteboardCanvas canvas;
    canvas.source = "mcp";
    canvas.timestamp = platform::now_epoch_ms();
    canvas.commands = std::move(commands);
    if (!storage::ipc::write_whiteboard_canvas(canvas, workspace_root)) {
        return error_result("vz_whiteboard(draw): failed to write the whiteboard state file");
    }
    storage::ipc::ActionMessage action;
    action.action = "open";
    action.title = "VibeZoo Whiteboard";
    action.message = format_str("Drew %zu shapes", count);
    action.timestamp = canvas.timestamp;
    if (!storage::ipc::write_action(storage::ipc::whiteboard_action_path(workspace_root),
                                    action)) {
        return error_result(
            "vz_whiteboard(draw): failed to write the whiteboard action signal");
    }

    std::string md = "### Whiteboard Drawing\n";
    md += format_str("- Commands: %zu", count);
    if (!type_counts.empty()) {
        md += " (";
        bool first = true;
        for (const auto& kv : type_counts) {
            if (!first) md += ", ";
            md += format_str("%s: %d", kv.first.c_str(), kv.second);
            first = false;
        }
        md += ")";
    }
    md += "\n- Canvas: " +
          platform::path_to_utf8(storage::ipc::whiteboard_path(workspace_root)) +
          " (_source=mcp, timestamp=" + std::to_string(canvas.timestamp) + ")\n";
    md += "- Action: open requested (signal written to the workspace action file; the VS Code "
          "window of this workspace renders it)\n";
    return text_result(md);
}

// ---------------------------------------------------------------------------
// read
// ---------------------------------------------------------------------------

struct ShapeInfo {
    int index = 0;
    std::string type;
    double left = 0.0, top = 0.0, width = 0.0, height = 0.0;
    double cx = 0.0, cy = 0.0;
    double x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0;
    double radius = 0.0;
    double opacity = 1.0;
    double stroke_width = 0.0;
    std::string fill, stroke, text, src;
    int point_count = 0;
    bool has_box = false;
};

ShapeInfo extract_shape(const ordered_json& cmd, int index) {
    ShapeInfo s;
    s.index = index;
    const auto type_it = cmd.find("type");
    s.type = (type_it != cmd.end() && type_it->is_string()) ? type_it->get<std::string>() : "unknown";
    const ordered_json* props = nullptr;
    const auto props_it = cmd.find("props");
    if (props_it != cmd.end() && props_it->is_object()) props = &*props_it;

    double scale_x = number_field(cmd, props, "scaleX", 1.0);
    double scale_y = number_field(cmd, props, "scaleY", 1.0);
    if (scale_x == 0.0) scale_x = 1.0;
    if (scale_y == 0.0) scale_y = 1.0;
    s.left = number_field(cmd, props, "left", 0.0);
    s.top = number_field(cmd, props, "top", 0.0);
    double width = number_field(cmd, props, "width", 0.0) * scale_x;
    double height = number_field(cmd, props, "height", 0.0) * scale_y;
    s.radius = number_field(cmd, props, "radius", 0.0);
    s.opacity = number_field(cmd, props, "opacity", 1.0);
    s.stroke_width = number_field(cmd, props, "strokeWidth", 0.0);
    s.fill = string_field(cmd, props, "fill");
    s.stroke = string_field(cmd, props, "stroke");
    s.text = string_field(cmd, props, "text");
    s.src = string_field(cmd, props, "src");
    if ((s.type == "circle" || s.type == "ellipse") && s.radius > 0.0) {
        width = 2.0 * s.radius * scale_x;
        height = 2.0 * s.radius * scale_y;
    }
    s.width = width;
    s.height = height;
    if (s.type == "line" || s.type == "arrow") {
        s.x1 = number_field(cmd, props, "x1", s.left);
        s.y1 = number_field(cmd, props, "y1", s.top);
        s.x2 = number_field(cmd, props, "x2", s.left + width);
        s.y2 = number_field(cmd, props, "y2", s.top + height);
        s.left = std::min(s.x1, s.x2);
        s.top = std::min(s.y1, s.y2);
        s.width = std::fabs(s.x2 - s.x1);
        s.height = std::fabs(s.y2 - s.y1);
        s.cx = (s.x1 + s.x2) / 2.0;
        s.cy = (s.y1 + s.y2) / 2.0;
        s.has_box = true;
    } else if (s.type == "freehand") {
        const ordered_json* pts = field_ptr(cmd, props, "points");
        bool have_bbox = false;
        if (pts != nullptr && pts->is_array() && !pts->empty()) {
            s.point_count = static_cast<int>(pts->size());
            double minx = 0.0, miny = 0.0, maxx = 0.0, maxy = 0.0;
            bool first = true;
            for (const auto& pt : *pts) {
                double x = 0.0, y = 0.0;
                bool valid = false;
                if (pt.is_object()) {
                    const auto xi = pt.find("x");
                    const auto yi = pt.find("y");
                    if (xi != pt.end() && xi->is_number() && yi != pt.end() && yi->is_number()) {
                        x = xi->get<double>();
                        y = yi->get<double>();
                        valid = true;
                    }
                } else if (pt.is_array() && pt.size() >= 2 && pt[0].is_number() &&
                           pt[1].is_number()) {
                    x = pt[0].get<double>();
                    y = pt[1].get<double>();
                    valid = true;
                }
                if (!valid) continue;
                if (first) {
                    minx = maxx = x;
                    miny = maxy = y;
                    first = false;
                } else {
                    minx = std::min(minx, x);
                    maxx = std::max(maxx, x);
                    miny = std::min(miny, y);
                    maxy = std::max(maxy, y);
                }
            }
            if (!first) {
                s.left = minx;
                s.top = miny;
                s.width = maxx - minx;
                s.height = maxy - miny;
                have_bbox = true;
            }
        }
        s.cx = s.left + s.width / 2.0;
        s.cy = s.top + s.height / 2.0;
        s.has_box = have_bbox || s.width > 0.0 || s.height > 0.0;
    } else if (s.type == "polygon") {
        const ordered_json* pts = field_ptr(cmd, props, "points");
        if (pts != nullptr && pts->is_array()) s.point_count = static_cast<int>(pts->size());
        s.cx = s.left + s.width / 2.0;
        s.cy = s.top + s.height / 2.0;
        s.has_box = s.width > 0.0 || s.height > 0.0;
    } else if (s.type == "clear") {
        s.has_box = false;
    } else {
        s.cx = s.left + s.width / 2.0;
        s.cy = s.top + s.height / 2.0;
        s.has_box = s.width > 0.0 || s.height > 0.0;
    }
    return s;
}

std::string describe_shape(const ShapeInfo& s) {
    std::string line = format_str("%d. **%s**", s.index + 1, s.type.c_str());
    if (s.type == "line" || s.type == "arrow") {
        const double len = std::hypot(s.x2 - s.x1, s.y2 - s.y1);
        line += format_str(" (x1,y1)=(%s,%s) -> (x2,y2)=(%s,%s) length=%s midpoint=(%s,%s)",
                           fmt_num(s.x1).c_str(), fmt_num(s.y1).c_str(), fmt_num(s.x2).c_str(),
                           fmt_num(s.y2).c_str(), fmt_num(len).c_str(), fmt_num(s.cx).c_str(),
                           fmt_num(s.cy).c_str());
    } else if (s.type == "clear") {
        line += " (clears the canvas)";
    } else {
        line += format_str(" left=%s top=%s width=%s height=%s center=(%s,%s)",
                           fmt_num(s.left).c_str(), fmt_num(s.top).c_str(),
                           fmt_num(s.width).c_str(), fmt_num(s.height).c_str(),
                           fmt_num(s.cx).c_str(), fmt_num(s.cy).c_str());
        if (s.radius > 0.0) line += " radius=" + fmt_num(s.radius);
    }
    if (s.type == "text" && !s.text.empty()) {
        std::string t = truncate_utf8(s.text, 80);
        for (char& c : t) {
            if (c == '\n' || c == '\r') c = ' ';
        }
        line += " text=\"" + t + "\"";
    }
    if (s.type == "polygon" || s.type == "freehand") {
        line += format_str(" points=%d", s.point_count);
    }
    if (s.type == "image") {
        if (s.src.empty()) {
            line += " src=(none)";
        } else if (s.src.size() > 64) {
            std::string preview = truncate_utf8(s.src, 64);
            for (char& c : preview) {
                if (c == '\n' || c == '\r') c = ' ';
            }
            line += " src=" + preview + format_str(" (%zu chars)", s.src.size());
        } else {
            line += " src=" + s.src;
        }
    }
    if (!s.fill.empty()) line += " fill=" + s.fill;
    if (!s.stroke.empty()) line += " stroke=" + s.stroke;
    if (s.stroke_width > 0.0) line += " strokeWidth=" + fmt_num(s.stroke_width);
    if (s.opacity != 1.0) line += " opacity=" + fmt_num(s.opacity);
    return line;
}

void append_spatial_analysis(const std::vector<ShapeInfo>& shapes, std::string& md) {
    std::vector<const ShapeInfo*> boxes;
    for (const ShapeInfo& s : shapes) {
        if (s.has_box && s.type != "clear") boxes.push_back(&s);
    }
    md += "\n#### Spatial Analysis\n";
    int overlap_pairs = 0;
    int aligned_pairs = 0;
    std::vector<std::string> overlap_examples;
    std::vector<std::string> labels;
    std::map<std::string, int> palette;
    double extent_w = 0.0, extent_h = 0.0;
    double avg_nn = 0.0;
    int nn_count = 0;
    if (boxes.empty()) {
        md += "- No positioned objects to analyse.\n";
    } else {
        double minx = boxes[0]->left;
        double miny = boxes[0]->top;
        double maxx = boxes[0]->left + boxes[0]->width;
        double maxy = boxes[0]->top + boxes[0]->height;
        for (const ShapeInfo* s : boxes) {
            minx = std::min(minx, s->left);
            miny = std::min(miny, s->top);
            maxx = std::max(maxx, s->left + s->width);
            maxy = std::max(maxy, s->top + s->height);
        }
        extent_w = maxx - minx;
        extent_h = maxy - miny;
        md += format_str("- Canvas extent: x=%s y=%s w=%s h=%s (%zu positioned objects)\n",
                         fmt_num(minx).c_str(), fmt_num(miny).c_str(), fmt_num(extent_w).c_str(),
                         fmt_num(extent_h).c_str(), boxes.size());
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            for (std::size_t j = i + 1; j < boxes.size(); ++j) {
                const ShapeInfo& a = *boxes[i];
                const ShapeInfo& b = *boxes[j];
                const double ix = std::min(a.left + a.width, b.left + b.width) -
                                  std::max(a.left, b.left);
                const double iy = std::min(a.top + a.height, b.top + b.height) -
                                  std::max(a.top, b.top);
                if (ix > 0.0 && iy > 0.0) {
                    ++overlap_pairs;
                    if (overlap_examples.size() < 5) {
                        overlap_examples.push_back(format_str("#%d %s / #%d %s", a.index + 1,
                                                              a.type.c_str(), b.index + 1,
                                                              b.type.c_str()));
                    }
                }
                if (std::fabs(a.left - b.left) <= 16.0 || std::fabs(a.cx - b.cx) <= 16.0 ||
                    std::fabs(a.top - b.top) <= 16.0 || std::fabs(a.cy - b.cy) <= 16.0) {
                    ++aligned_pairs;
                }
            }
        }
        for (const ShapeInfo* s : boxes) {
            double best = -1.0;
            for (const ShapeInfo* o : boxes) {
                if (o == s) continue;
                const double d = std::hypot(s->cx - o->cx, s->cy - o->cy);
                if (best < 0.0 || d < best) best = d;
            }
            if (best >= 0.0) {
                avg_nn += best;
                ++nn_count;
            }
        }
    }
    std::string overlap_line = format_str("- Overlapping pairs: %d", overlap_pairs);
    if (!overlap_examples.empty()) {
        overlap_line += " [";
        for (std::size_t i = 0; i < overlap_examples.size(); ++i) {
            if (i > 0) overlap_line += "; ";
            overlap_line += overlap_examples[i];
        }
        overlap_line += "]";
    }
    md += overlap_line + "\n";
    if (!boxes.empty()) {
        md += format_str("- Aligned pairs (<=16px on an edge or center): %d\n", aligned_pairs);
        if (nn_count > 0) {
            md += format_str("- Average nearest-neighbor distance: %s px\n",
                             fmt_num(avg_nn / static_cast<double>(nn_count)).c_str());
        }
    }
    for (const ShapeInfo& s : shapes) {
        if (s.type == "text" && !s.text.empty()) labels.push_back(s.text);
        if (!s.fill.empty()) ++palette[s.fill];
    }
    md += format_str("- Text labels: %zu\n", labels.size());
    if (!labels.empty()) {
        std::string joined;
        for (std::size_t i = 0; i < labels.size() && i < 8; ++i) {
            if (i > 0) joined += ", ";
            joined += "\"" + labels[i] + "\"";
        }
        md += "- Label text: " + joined + "\n";
    }
    if (!palette.empty()) {
        md += "- Fill palette:";
        int shown = 0;
        for (const auto& kv : palette) {
            if (shown >= 8) break;
            md += format_str(" %s x%d", kv.first.c_str(), kv.second);
            ++shown;
        }
        md += "\n";
    }

    md += "\n#### UX Suggestions\n";
    if (shapes.empty()) {
        md += "- The canvas is empty: draw shapes before asking for design feedback.\n";
        return;
    }
    if (overlap_pairs > 0) {
        md += format_str(
            "- %d overlapping pair(s): separate them, reduce opacity, or group them so both "
            "layers stay readable.\n",
            overlap_pairs);
    }
    if (boxes.size() >= 2 && aligned_pairs == 0) {
        md += "- No shared edges or centers within 16px: align related items to tighten the layout.\n";
    }
    if (labels.empty() && shapes.size() >= 3) {
        md += "- No text labels: add short labels so each shape's role is obvious.\n";
    } else if (!labels.empty()) {
        md += format_str(
            "- %zu label(s) present: keep font size >= 14px and text/background contrast >= "
            "4.5:1.\n",
            labels.size());
    }
    if (palette.size() >= 5) {
        md += format_str(
            "- %zu distinct fill colors: consolidate to a 3-4 color palette for a consistent "
            "look.\n",
            palette.size());
    }
    if (extent_h > 0.0 && extent_w > extent_h * 2.0) {
        md += "- Layout is horizontally stretched: consider grouping shapes or using two rows.\n";
    } else if (extent_w > 0.0 && extent_h > extent_w * 2.0) {
        md += "- Layout is vertically stretched: consider balancing content into columns.\n";
    }
    md += "- Hierarchy: size primary elements at least 1.5x larger than secondary ones.\n";
}

bool is_base64_payload(std::string_view s) {
    if (s.empty()) return false;
    for (const char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=' ||
                        c == '\n' || c == '\r';
        if (!ok) return false;
    }
    return true;
}

mcp::ToolResult handle_read(const json& args, const std::string& workspace_root) {
    const bool analyze = arg_bool(args, "analyze", false);
    const bool include_image = arg_bool(args, "include_image", true);
    const auto data = storage::ipc::read_whiteboard(workspace_root);
    if (!data || !data->is_object()) {
        return text_result(
            "### Whiteboard State\n- Whiteboard is empty (no readable whiteboard state for "
            "this workspace).\n");
    }
    const ordered_json& board = *data;
    std::string md = "### Whiteboard State\n";
    const std::string source = string_field(board, nullptr, "_source");
    if (!source.empty()) md += "- Source: " + source + "\n";
    std::int64_t timestamp = 0;
    if (const auto it = board.find("timestamp"); it != board.end()) {
        timestamp = storage::ipc::coerce_timestamp_ms(*it);
    }
    if (timestamp > 0) {
        md += format_str("- Updated: %s (%lld ms)\n", format_time_utc(timestamp).c_str(),
                         static_cast<long long>(timestamp));
    }

    const std::string type = string_field(board, nullptr, "type");
    std::string image = string_field(board, nullptr, "image");
    // Precedence: a raster snapshot written after a capture (type retagged to
    // canvasState by the extension) is the live canvas and must win over the
    // stale capture image. A fresh capture keeps type "screenshot" and its
    // image stays authoritative.
    const std::string raster = string_field(board, nullptr, "raster_base64");
    if (!raster.empty() && (image.empty() || type != "screenshot")) {
        image = raster.rfind("data:", 0) == 0 ? raster
                                              : "data:image/png;base64," + raster;
    }
    if (type == "screenshot" || !image.empty()) {
        const double width = number_field(board, nullptr, "width", 0.0);
        const double height = number_field(board, nullptr, "height", 0.0);
        const auto to_dim = [](double v) {
            const long long n = std::llround(v);
            if (n < 0) return 0;
            if (n > 2147483647LL) return 2147483647;
            return static_cast<int>(n);
        };
        const int iw = to_dim(width);
        const int ih = to_dim(height);
        md += "- Type: screenshot\n";
        md += format_str("- Resolution: %dx%d\n", iw, ih);
        const double origin_left = number_field(board, nullptr, "origin_left", 0.0);
        const double origin_top = number_field(board, nullptr, "origin_top", 0.0);
        const double scale = number_field(board, nullptr, "scale", 0.0);
        if (scale > 0.0) {
            md += format_str(
                "- Raster: %dx%d crop of the canvas at (x=%s, y=%s), rendered at %sx — map image "
                "pixels back to canvas coordinates before aiming draw commands: canvas_x = %s + "
                "px/%s, canvas_y = %s + py/%s.\n",
                iw, ih, fmt_num(origin_left).c_str(), fmt_num(origin_top).c_str(),
                fmt_num(scale).c_str(), fmt_num(origin_left).c_str(), fmt_num(scale).c_str(),
                fmt_num(origin_top).c_str(), fmt_num(scale).c_str());
        } else {
            md += format_str("- Canvas: screenshot %dx%d, updated %lld%s, objects: raster "
                             "snapshot\n",
                             iw, ih, static_cast<long long>(timestamp),
                             timestamp > 0 ? " ms" : "");
        }
        // Data URL prefix: keep the declared image mime (jpeg/png/...), default png.
        std::string mime = "image/png";
        std::string payload = image;
        if (image.rfind("data:", 0) == 0) {
            const std::size_t comma = image.find(',');
            if (comma == std::string::npos) {
                payload.clear();
            } else {
                const std::string header = image.substr(5, comma - 5);
                const std::size_t semi = header.find(';');
                const std::string declared =
                    semi == std::string::npos ? header : header.substr(0, semi);
                if (declared.rfind("image/", 0) == 0) mime = declared;
                payload = image.substr(comma + 1);
            }
        }
        const std::size_t payload_len = payload.size();
        md += format_str("- Image: %s (%zu base64 chars, ~%zu bytes)\n", mime.c_str(), payload_len,
                         payload_len / 4 * 3);
        if (const auto it = board.find("commands");
            it != board.end() && it->is_array() && !it->empty()) {
            md += format_str("- Commands retained: %zu (vector state kept alongside the raster)\n",
                             it->size());
        }
        // Primary vision path: decode to a real file the client can open with
        // its vision/file tool. The MCP image block below is kept as a secondary
        // channel, but Zoo Code renders it as truncated text, so the file path
        // is the delivery that actually reaches the model's eyes.
        if (!is_base64_payload(payload)) {
            md += "- Image file: not saved (image payload is not valid base64)\n";
        } else {
            const std::vector<std::uint8_t> decoded = crypto::base64_decode(payload);
            if (decoded.empty()) {
                md += "- Image file: not saved (image payload failed to decode)\n";
            } else {
                const vision::ImageProbe probe =
                    vision::probe_image_bytes(decoded.data(), decoded.size());
                if (!probe.ok) {
                    md += "- Image file: not saved (decoded payload is not a valid image: " +
                          probe.error + ")\n";
                } else {
                    std::string ext = "png";
                    if (mime == "image/jpeg" || mime == "image/jpg") ext = "jpg";
                    const std::filesystem::path dir = storage::ipc::whiteboard_dir(workspace_root);
                    const std::filesystem::path file = dir / ("latest." + ext);
                    std::error_code ec;
                    std::filesystem::create_directories(dir, ec);
                    const bool saved = platform::atomic_write_text(
                        file, std::string_view(reinterpret_cast<const char*>(decoded.data()),
                                               decoded.size()));
                    if (saved) {
                        md += "- Image file: " + platform::path_to_utf8(file) +
                              format_str(
                                  " (%zu bytes, %dx%d) — open this file to see the canvas as an "
                                  "image.\n",
                                  decoded.size(), probe.width, probe.height);
                        if (workspace_root.empty()) {
                            md += "- Note: no workspace root in this session; saved under the "
                                  "legacy shared VIBEZOO_HOME/whiteboard directory (deprecated, "
                                  "call with a workspace to isolate artifacts).\n";
                        }
                    } else {
                        md += "- Image file: failed to save to " + platform::path_to_utf8(file) +
                              "\n";
                    }
                }
            }
        }
        if (analyze) {
            md += "\n#### UX Suggestions\n";
            md += "- Screenshot captured: open the Image file above with your vision tool, or "
                  "call vz_inspect_file(analyze) for spatial stats or OCR.\n";
        }
        mcp::ToolResult result = text_result(md);
        if (!include_image) {
            md += "- Inline image: omitted (include_image=false)\n";
        } else if (!is_base64_payload(payload)) {
            md += "- Inline image omitted: image payload is not valid base64\n";
        } else if (payload_len > kMaxInlineImageBase64Bytes) {
            md += format_str(
                "- Inline image omitted: %zu base64 chars exceeds the 3.5 MiB inline cap\n",
                payload_len);
        } else if (md.size() + payload_len + 1024 > mcp::kMaxResponseBytes) {
            md += "- Inline image omitted: response would exceed the 4 MiB MCP cap\n";
        } else {
            md += format_str("- Inline image: attached (%s, %zu base64 chars)\n", mime.c_str(),
                             payload_len);
            result.image_base64 = std::move(payload);
            result.image_mime = mime;
        }
        result.text = md;
        return result;
    }

    const ordered_json* commands = nullptr;
    if (const auto it = board.find("commands"); it != board.end() && it->is_array()) {
        commands = &*it;
    } else if (const auto it2 = board.find("objects");
               it2 != board.end() && it2->is_array()) {
        commands = &*it2;
    }
    if (commands == nullptr || commands->empty()) {
        md += "- Objects: 0\n- The whiteboard has no drawing commands.\n";
        return text_result(md);
    }
    std::vector<ShapeInfo> shapes;
    shapes.reserve(commands->size());
    std::map<std::string, int> type_counts;
    for (std::size_t i = 0; i < commands->size(); ++i) {
        ShapeInfo info = extract_shape((*commands)[i], static_cast<int>(i));
        ++type_counts[info.type];
        shapes.push_back(std::move(info));
    }
    md += format_str("- Objects: %zu\n", shapes.size());
    md += "- Types:";
    for (const auto& kv : type_counts) {
        md += format_str(" %s=%d", kv.first.c_str(), kv.second);
    }
    md += "\n\n#### Objects\n";
    for (const ShapeInfo& s : shapes) md += describe_shape(s) + "\n";
    if (analyze) append_spatial_analysis(shapes, md);
    return text_result(md);
}

// ---------------------------------------------------------------------------
// capture
// ---------------------------------------------------------------------------

std::string build_screenshot_analysis_impl(const std::vector<std::uint8_t>& png,
                                           const std::string& workspace_root,
                                           std::string& error) {
    vision::SsaOptions options;
    options.detail = "low";
    options.file_name = "screen.png";
    options.file_size = png.size();
    const vision::SsaResult ssa = vision::analyze_ssa_v3(png.data(), png.size(), options);
    if (!ssa.ok) {
        error = "SSA analysis failed: " + ssa.error;
        return {};
    }
    const std::filesystem::path cache =
        storage::ipc::whiteboard_dir(workspace_root) / "whiteboard-capture.png";
    std::error_code ec;
    std::filesystem::create_directories(cache.parent_path(), ec);
    if (!platform::atomic_write_text(
            cache, std::string_view(reinterpret_cast<const char*>(png.data()), png.size()))) {
        error = "cannot save captured PNG for OCR";
        return {};
    }
    std::string report = "\n" + ssa.markdown;
    std::string lang = settings::instance().inspect.ocr_lang_default;
    if (lang.empty() || lang == "auto") lang = "eng";
    const vision::OcrResult ocr = vision::run_ocr(cache, lang);
    report += "\n### OCR Text Extraction\n";
    if (!ocr.available) {
        report += "- OCR skipped: " + ocr.error + "\n";
    } else if (ocr.ok && !ocr.text.empty()) {
        report += "- Engine: tesseract\n";
        report += format_str("- Words: %d\n- Lines: %d\n\n", ocr.word_count, ocr.line_count);
        report += wrap_untrusted_content(
                      "whiteboard_ocr", md_code_block("text", truncate_utf8(ocr.text, 4000))) +
                  "\n";
    } else if (ocr.ok) {
        report += "- No text detected in image.\n";
    } else {
        report += "- OCR failed: " + ocr.error + "\n";
    }
    return report;
}

mcp::ToolResult capture_screen(bool analyze, const std::string& workspace_root) {
    std::vector<std::uint8_t> png;
    if (!platform::capture_screen_png(png) || png.empty()) {
        return error_result(
            "vz_whiteboard(capture): screen capture failed (no interactive desktop, BitBlt "
            "error, or captured PNG exceeded the 16 MiB cap)");
    }
    if (png.size() > kMaxWhiteboardCapturePngBytes) {
        return error_result(format_str(
            "vz_whiteboard(capture): captured PNG exceeds 16 MiB whiteboard cap (%zu bytes)",
            png.size()));
    }
    const vision::ImageProbe probe = vision::probe_image_bytes(png.data(), png.size());
    if (!probe.ok) {
        return error_result("vz_whiteboard(capture): captured PNG rejected: " + probe.error);
    }
    storage::ipc::WhiteboardScreenshot shot;
    shot.timestamp = platform::now_epoch_ms();
    shot.width = probe.width;
    shot.height = probe.height;
    shot.image_base64 = crypto::base64_encode(png.data(), png.size());
    if (!storage::ipc::write_whiteboard_screenshot(shot, workspace_root)) {
        return error_result(
            "vz_whiteboard(capture): failed to write the whiteboard state file");
    }
    storage::ipc::ActionMessage action;
    action.action = "open";
    action.title = "VibeZoo Whiteboard";
    action.message = format_str("Screen captured %dx%d", probe.width, probe.height);
    action.timestamp = shot.timestamp;
    if (!storage::ipc::write_action(storage::ipc::whiteboard_action_path(workspace_root),
                                    action)) {
        return error_result(
            "vz_whiteboard(capture): failed to write the whiteboard action signal");
    }
    std::string md = "### Screen Capture\n";
    md += format_str("- Captured: %dx%d px\n", probe.width, probe.height);
    md += format_str("- PNG: %zu bytes (%zu base64 chars)\n", png.size(),
                     shot.image_base64.size());
    md += "- Saved: " + platform::path_to_utf8(storage::ipc::whiteboard_path(workspace_root)) +
          " (type=screenshot, _source=mcp)\n";
    md += "- Action: open requested (signal written to the workspace action file; the VS Code "
          "window of this workspace renders it)\n";
    if (analyze) {
        std::string error;
        const std::string report = build_screenshot_analysis_impl(png, workspace_root, error);
        if (report.empty()) return error_result("vz_whiteboard(capture): " + error);
        md += report;
    }
    return text_result(md);
}

mcp::ToolResult capture_dropzone(const std::string& workspace_root) {
    const std::int64_t now = platform::now_epoch_ms();
    storage::ipc::ActionMessage action;
    action.action = "open";
    action.title = "VibeZoo Drop Zone";
    action.timestamp = now;
    if (!storage::ipc::write_action(storage::ipc::dropzone_action_path(workspace_root),
                                    action)) {
        return error_result(
            "vz_whiteboard(capture): failed to write the dropzone action signal");
    }
    storage::ipc::DzSession session;
    bool kept_existing = false;
    const bool wrote = storage::ipc::update_dz_session(workspace_root, [&](storage::ipc::DzSession& s) {
        kept_existing = s.started_at > 0 || !s.history.empty() || s.last_upload.has_value();
        if (s.started_at <= 0) s.started_at = now;
        s.action = "dropzone_open";
        session = s;
    });
    if (!wrote) {
        return error_result(
            "vz_whiteboard(capture): failed to write the dropzone session file");
    }
    std::string md = "### File Drop Zone\n";
    md += "- Action: open (VibeZoo Drop Zone) via the workspace action file\n";
    md += format_str("- Session: %s in the workspace uploads dir%s\n",
                     kept_existing ? "kept existing" : "started",
                     kept_existing ? " (history preserved)" : " (history empty)");
    md += format_str("- History entries: %zu\n", session.history.size());
    md += "- After uploading, call vz_inspect_file(action=\"list_uploads\") or "
          "vz_inspect_file(action=\"analyze\", file_path=..., track_dropzone=true).\n";
    return text_result(md);
}

mcp::ToolResult capture_file_picker(const std::string& workspace_root) {
    storage::ipc::ActionMessage action;
    action.action = "open_file_picker";
    action.title = "VibeZoo Image File Picker";
    action.timestamp = platform::now_epoch_ms();
    if (!storage::ipc::write_action(storage::ipc::whiteboard_action_path(workspace_root),
                                    action)) {
        return error_result(
            "vz_whiteboard(capture): failed to write the whiteboard action signal");
    }
    std::string md = "### File Picker\n";
    md += "- Action: open_file_picker (VibeZoo Image File Picker)\n";
    md += "- Files land in <workspace uploads dir>/<YYYY-MM-DD>/dropped_image.png and are "
          "recorded in dz_session.json.\n";
    md += "- Then call vz_inspect_file(action=\"analyze\", file_path=\"...\").\n";
    return text_result(md);
}

}  // namespace

std::string build_screenshot_analysis(const std::vector<std::uint8_t>& png, std::string& error) {
    return build_screenshot_analysis_impl(png, std::string(), error);
}

mcp::ToolResult handle_whiteboard(const json& args, mcp::ServerContext& ctx) {
    const std::string workspace_root = ctx.workspace_root;
    const std::string action = arg_string(args, "action");
    if (action == "draw") return handle_draw(args, workspace_root);
    if (action == "read") return handle_read(args, workspace_root);
    if (action == "capture") {
        const std::string source = arg_string(args, "source", "screen");
        if (source == "screen") return capture_screen(arg_bool(args, "analyze", false),
                                                      workspace_root);
        if (source == "dropzone") return capture_dropzone(workspace_root);
        if (source == "file") return capture_file_picker(workspace_root);
        return error_result("vz_whiteboard(capture): unknown source '" + source +
                            "' (use screen|dropzone|file)");
    }
    return error_result("vz_whiteboard: unknown action '" + action +
                        "' (use draw|read|capture)");
}

namespace {

[[maybe_unused]] const bool kWhiteboardRegistered =
    mcp::ToolRegistry::instance().add("vz_whiteboard", &handle_whiteboard);

}  // namespace

}  // namespace vibezoo::tools
