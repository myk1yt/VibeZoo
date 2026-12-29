// VibeZoo native -- structured JSONL debug logger implementation (FIX-086).
#include "platform/debug_log.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "nlohmann/json.hpp"

#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"

namespace vibezoo::debug_log {

namespace {

constexpr std::uintmax_t kMaxLogBytes = 5u * 1024u * 1024u;
std::mutex g_log_mutex;

}  // namespace

std::filesystem::path log_path() {
    return platform::vibezoo_home() / L"logs" / L"mcp.jsonl";
}

std::string workspace_key(std::string_view workspace_root) {
    if (workspace_root.empty()) return {};
    std::string norm(workspace_root);
    for (char& c : norm) {
        if (c == '/') {
            c = '\\';
        } else if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    while (!norm.empty() && norm.back() == '\\') norm.pop_back();
    const std::vector<std::uint8_t> digest = crypto::sha256(
        reinterpret_cast<const std::uint8_t*>(norm.data()), norm.size());
    return crypto::hex_encode(digest.data(), 8);  // 16 hex chars
}

bool emit_fields(std::string_view json_object_line) {
    if (json_object_line.empty()) return false;
    std::lock_guard<std::mutex> lock(g_log_mutex);
    const std::filesystem::path path = log_path();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;

    // Single rotation: over 5 MiB, mcp.jsonl becomes mcp.jsonl.1.
    ec.clear();
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (!ec && size > kMaxLogBytes) {
        const std::filesystem::path rotated = platform::path_from_utf8(
            platform::path_to_utf8(path) + ".1");
        std::error_code rec;
        std::filesystem::remove(rotated, rec);
        rec.clear();
        std::filesystem::rename(path, rotated, rec);
        if (rec) return false;
    }

    std::ofstream out(platform::path_for_io(path), std::ios::binary | std::ios::app);
    if (!out) return false;
    out.write(json_object_line.data(), static_cast<std::streamsize>(json_object_line.size()));
    if (json_object_line.back() != '\n') out.put('\n');
    out.flush();
    return static_cast<bool>(out);
}

bool emit(const Entry& entry) {
    nlohmann::ordered_json j = nlohmann::ordered_json::object();
    j["ts_ms"] = platform::now_epoch_ms();
    j["method"] = entry.method;
    j["tool"] = entry.tool;
    j["action"] = entry.action;
    j["duration_ms"] = entry.duration_ms;
    j["workspace_key"] = entry.workspace_key;
    j["is_error"] = entry.is_error;
    if (entry.error_code.empty()) {
        j["error_code"] = nullptr;
    } else {
        j["error_code"] = entry.error_code;
    }
    const std::string line =
        j.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace) + "\n";
    return emit_fields(line);
}

}  // namespace vibezoo::debug_log
