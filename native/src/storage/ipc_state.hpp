// VibeZoo native -- typed atomic readers/writers for the 7 IPC JSON files
// (blueprint §8.2). Writes go through platform::atomic_write_text; reads are
// tolerant of missing/partial/corrupt files and legacy timestamp formats.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace vibezoo::storage::ipc {

using nlohmann::ordered_json;

// ---------------------------------------------------------------------------
// Generic tolerant primitives
// ---------------------------------------------------------------------------

// Tolerant JSON read: missing file / BOM / parse error / non-object -> nullopt.
std::optional<ordered_json> read_json_file(const std::filesystem::path& path);

// Atomic minified write with error_handler_t::replace.
bool write_json_file(const std::filesystem::path& path, const ordered_json& j);

// Timestamp coercion: int64 epoch-ms as-is; legacy epoch-seconds (<1e11)
// scaled up; ISO-8601 strings parsed; anything else -> 0.
std::int64_t coerce_timestamp_ms(const ordered_json& j);

// ---------------------------------------------------------------------------
// #1 whiteboard state (canvas | screenshot)
// Scoped per workspace: <VIBEZOO_HOME>/workspaces/<key>/whiteboard.json where
// <key> = first 16 hex chars of sha256 over the normalized workspace root.
// An empty workspace_root falls back to the legacy home-level file so both
// sides resolve the same path. State JSON shape:
//   {_source, version, timestamp, commands: [...], raster_base64?, image?,
//    type?, width?, height?}
// A screenshot capture preserves the commands vector and adds raster_base64.
// ---------------------------------------------------------------------------
struct DrawCommand {
    std::string type;  // polygon|rect|circle|line|text|arrow|freehand|clear|image
    ordered_json props;
};

struct WhiteboardCanvas {
    std::int64_t timestamp = 0;
    std::string source = "mcp";  // "_source": "mcp" | "canvasState"
    std::vector<DrawCommand> commands;
};

struct WhiteboardScreenshot {
    std::int64_t timestamp = 0;
    int width = 0;
    int height = 0;
    std::string image_base64;  // bare base64; writer wraps in data:image/png;base64,
};

std::string workspace_key(const std::string& workspace_root);
std::filesystem::path whiteboard_path(const std::string& workspace_root = {});
// Workspace-scoped whiteboard artifact directory (latest.png/jpg, capture):
// <VIBEZOO_HOME>/workspaces/<key>/whiteboard. An empty workspace_root falls
// back to the legacy shared <VIBEZOO_HOME>/whiteboard directory.
std::filesystem::path whiteboard_dir(const std::string& workspace_root = {});
bool write_whiteboard_canvas(const WhiteboardCanvas& canvas,
                             const std::string& workspace_root = {});
bool write_whiteboard_screenshot(const WhiteboardScreenshot& shot,
                                 const std::string& workspace_root = {});
std::optional<ordered_json> read_whiteboard(
    const std::string& workspace_root = {});  // raw tolerant read (Phase-3 parses)

// ---------------------------------------------------------------------------
// #2 whiteboard action signal — workspace-scoped like the state file so only
// the VS Code window of the invoking workspace opens the panel.
// #3/#4 UI-preview and dropzone action signals — workspace-scoped the same way.
// ---------------------------------------------------------------------------
struct ActionMessage {
    std::string action;                    // open|close|open_file_picker|open_ui
    std::string title;
    std::optional<std::string> message;
    std::optional<std::string> framework;  // #3 only (react|vue|html|...)
    std::optional<std::string> code;       // #3 only
    std::int64_t timestamp = 0;
};

std::filesystem::path whiteboard_action_path(const std::string& workspace_root = {});
std::filesystem::path ui_action_path(const std::string& workspace_root = {});
std::filesystem::path dropzone_action_path(const std::string& workspace_root = {});
bool write_action(const std::filesystem::path& path, const ActionMessage& msg);

// ---------------------------------------------------------------------------
// #5/#6 dropzone uploads + session — workspace-scoped like the whiteboard so
// each workspace keeps its own upload history.
// ---------------------------------------------------------------------------
struct UploadRecord {
    std::string file_path;
    std::string file_name;
    std::optional<std::int64_t> size;
    std::optional<std::string> mime_type;
    std::int64_t timestamp = 0;
};

struct DzSession {
    std::int64_t started_at = 0;
    std::string action = "dropzone_open";  // dropzone_open|upload
    std::optional<UploadRecord> last_upload;
    std::vector<UploadRecord> history;     // writer enforces max 10
};

std::filesystem::path uploads_dir(const std::string& workspace_root = {});
std::filesystem::path dz_session_path(const std::string& workspace_root = {});
std::filesystem::path latest_upload_path(const std::string& workspace_root = {});
bool write_dz_session(const DzSession& session, const std::string& workspace_root = {});
// Serialized read-modify-write of dz_session.json under a sibling FileLock
// (<dz_session.json>.lock, 500 ms timeout) so concurrent record_dropzone /
// capture_dropzone writers from parallel sessions cannot lose history.
bool update_dz_session(const std::string& workspace_root,
                       const std::function<void(DzSession&)>& mutate);
bool write_latest_upload(const UploadRecord& record, const std::string& workspace_root = {});
std::optional<DzSession> read_dz_session(const std::string& workspace_root = {});
std::optional<UploadRecord> read_latest_upload(const std::string& workspace_root = {});

// ---------------------------------------------------------------------------
// #7 ~/.vibezoo-errors/registry.json -- owned by storage::ErrorRegistry;
// exposed here for completeness (doctor/dashboard read paths come in Phase 4).
// ---------------------------------------------------------------------------
std::filesystem::path error_registry_path();

}  // namespace vibezoo::storage::ipc
