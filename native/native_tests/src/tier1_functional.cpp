// Tier 1 -- all 6 vz_* tools, every action, end-to-end over a piped
// serve-stdio session in an isolated sandbox (blueprint §9 Phase 4).
#include <string>

#include "harness.hpp"
#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "storage/ipc_state.hpp"
#include "vision/ssa_engine.hpp"

namespace {

using vztest::json;
using vztest::RpcReply;
using vztest::logf;

int g_id = 10;

std::string backup_dir_files(const std::filesystem::path& home) {
    // Collects .bak file names under ~/.vibezoo-backup for assertions.
    const std::filesystem::path root = home / ".vibezoo-backup";
    std::string names;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->is_regular_file(ec)) names += it->path().filename().string() + ";";
    }
    return names;
}

}  // namespace

int main() {
    vztest::TempDir td("tier1_functional");
    const std::filesystem::path home = td.sub("home");
    vztest::isolate_user_env(home);
    const std::filesystem::path exe = vztest::exe_path();
    const std::filesystem::path ws = td.sub("ws");
    vztest::make_multilang_workspace(ws);

    // Extra fixtures: audit target, patch target, rename target, PNG, diff file.
    vztest::write_text(
        ws / "audit" / "secrets.ts",
        "const awsKey = \"AKIAIOSFODNN7EXAMPLE\";\n"
        "// TODO: rotate this credential\n"
        "export function guarded(): string {\n"
        "  return awsKey;\n"
        "}\n");
    vztest::write_text(ws / "patch_me.txt",
                       "old value line\nkeep this line\n");
    vztest::write_text(ws / "rename_me.ts",
                       "export const targetName = 1;\n"
                       "export function useTarget(): number {\n"
                       "  // targetName stays in this comment\n"
                       "  const msg = \"targetName in a string\";\n"
                       "  return targetName + 1;\n"
                       "}\n");
    vztest::write_text(ws / "diffme.ts",
                       "export function diffTarget(a: number): number {\n"
                       "  return a;\n"
                       "}\n");
    const std::vector<std::uint8_t> png = vztest::solid_png(64, 64, 255, 0, 0);
    VZ_CHECK_MSG(png.size() > 100, "solid PNG generated");
    vztest::write_text(ws / "red.png",
                       std::string_view(reinterpret_cast<const char*>(png.data()), png.size()));

    // Seed the dropzone session (workspace-scoped uploads dir, sandboxed).
    const long long now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
    json dz = {{"started_at", now_ms},
               {"action", "upload"},
               {"last_upload",
                {{"file_path", "C:/uploads/photo.png"},
                 {"file_name", "photo.png"},
                 {"size", 1234},
                 {"mime_type", "image/png"},
                 {"timestamp", now_ms}}},
               {"history",
                json::array({{{"file_path", "C:/uploads/photo.png"},
                              {"file_name", "photo.png"},
                              {"size", 1234},
                              {"mime_type", "image/png"},
                              {"timestamp", now_ms}}})}};
    vztest::write_text(
        vibezoo::storage::ipc::uploads_dir(vibezoo::platform::path_to_utf8(ws)) /
            "dz_session.json",
        dz.dump());

    // Git repository for vz_audit(diff).
    {
        vztest::RunResult r = vztest::run_exe("git", {L"init"}, ws, 60000);
        VZ_CHECK_MSG(r.exit_code == 0, "git init");
        r = vztest::run_exe("git", {L"add", L"-A"}, ws, 60000);
        VZ_CHECK_MSG(r.exit_code == 0, "git add");
        r = vztest::run_exe("git",
                            {L"-c", L"user.email=tier@example.com", L"-c", L"user.name=tier",
                             L"commit", L"-m", L"fixture"},
                            ws, 60000);
        VZ_CHECK_MSG(r.exit_code == 0,
                     "git commit (exit " + std::to_string(r.exit_code) + "): " + r.err);
    }

    // Spawn serve-stdio with the sandboxed environment.
    std::string spawn_error;
    vztest::EnvOverrides env = {
        {L"USERPROFILE", home.wstring()},
        {L"VIBEZOO_HOME", home.wstring()},
        {L"APPDATA", (home / "AppData" / "Roaming").wstring()},
    };
    auto session = vztest::ChildSession::spawn(exe, {L"serve-stdio"}, ws, env, &spawn_error);
    VZ_CHECK_MSG(session != nullptr, "spawn serve-stdio: " + spawn_error);
    if (!session) return vztest::report("tier1_functional");
    vztest::ChildSession& s = *session;

    // ---- initialize handshake --------------------------------------------
    {
        vztest::Stopwatch sw;
        std::string err;
        const bool ok = vztest::do_initialize(s, 1, &err);
        VZ_CHECK_MSG(ok, "initialize handshake: " + err);
        if (!ok) return vztest::report("tier1_functional");
        logf("[tier1] initialize: %lld ms\n", sw.elapsed_ms());
    }

    // ---- tools/list sanity -------------------------------------------------
    {
        RpcReply r = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                               {"id", 2},
                                               {"method", "tools/list"},
                                               {"params", json::object()}});
        VZ_CHECK(r.ok && r.msg["result"]["tools"].size() == 6);
    }

    int id = 10;
    vztest::Stopwatch sw;

    // ---- vz_code_graph: outline -------------------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_code_graph",
                                       {{"action", "outline"}, {"max_tokens", 4000}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "outline not isError: " + text.substr(0, 200));
        VZ_CHECK_MSG(text.find("## Outline") != std::string::npos, "outline heading");
        VZ_CHECK_MSG(text.find("mainEntry") != std::string::npos, "outline has mainEntry");
        VZ_CHECK_MSG(text.find("L3-6") != std::string::npos,
                     "mainEntry line range L3-6 in outline: " + text.substr(0, 400));
        VZ_CHECK_MSG(text.find("app.ts") != std::string::npos, "outline lists app.ts");
        logf("[tier1] code_graph outline: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_code_graph: references ----------------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_code_graph",
                                       {{"action", "references"}, {"symbol", "helper"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "references not isError");
        VZ_CHECK_MSG(text.find("## References: `helper`") != std::string::npos,
                     "references heading");
        VZ_CHECK_MSG(text.find("Definitions: 1") != std::string::npos,
                     "helper has 1 definition: " + text.substr(0, 300));
        VZ_CHECK_MSG(text.find("app.ts") != std::string::npos, "reference hit in app.ts");
        logf("[tier1] code_graph references: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_code_graph: call_graph ----------------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_code_graph",
                                       {{"action", "call_graph"}, {"depth", 2}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "call_graph not isError");
        VZ_CHECK_MSG(text.find("## Call graph") != std::string::npos, "call_graph heading");
        VZ_CHECK_MSG(text.find("`mainEntry` -> `helper`") != std::string::npos,
                     "edge mainEntry -> helper: " + text.substr(0, 400));
        logf("[tier1] code_graph call_graph: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_code_graph: dependencies (circular pair) ----------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_code_graph",
                                       {{"action", "dependencies"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "dependencies not isError");
        VZ_CHECK_MSG(text.find("## Dependencies") != std::string::npos,
                     "dependencies heading");
        VZ_CHECK_MSG(text.find("### Cycles") != std::string::npos,
                     "circular import pair reported: " + text.substr(0, 600));
        VZ_CHECK_MSG(text.find("app.ts") != std::string::npos &&
                         text.find("util.ts") != std::string::npos,
                     "cycle mentions app.ts and util.ts");
        logf("[tier1] code_graph dependencies: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_code_graph: impact --------------------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_code_graph",
                                       {{"action", "impact"}, {"symbol", "helper"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "impact not isError");
        VZ_CHECK_MSG(text.find("## Impact") != std::string::npos, "impact heading");
        VZ_CHECK_MSG(text.find("Caller (hop 1)") != std::string::npos &&
                         text.find("mainEntry") != std::string::npos,
                     "helper caller hop found: " + text.substr(0, 400));
        logf("[tier1] code_graph impact: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_code_graph: impact(target_path) reverse importer (FIX-007/026) --
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_code_graph",
                                       {{"action", "impact"}, {"target_path", "src/util.ts"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r),
                     "impact target_path not isError: " + text.substr(0, 200));
        VZ_CHECK_MSG(text.find("- Reverse importer: `src/app.ts` -> `src/util.ts`") !=
                         std::string::npos,
                     "target_path impact lists the reverse importer: " + text.substr(0, 500));
        logf("[tier1] code_graph impact target: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_audit: diff (git repo) ----------------------------------------
    // Runs BEFORE the refactor tests so the only working-tree change vs the
    // fixture commit is diffme.ts (refactor would add two more changed files).
    {
        vztest::write_text(ws / "diffme.ts",
                           "export function diffTarget(a: number): number {\n"
                           "  return a + 1;\n"
                           "}\n");
        RpcReply r = vztest::tool_call(s, id++, "vz_audit", {{"action", "diff"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "audit diff not isError: " + text);
        VZ_CHECK_MSG(text.find("## Diff audit") != std::string::npos, "diff audit heading");
        VZ_CHECK_MSG(text.find("Changed source files: 1") != std::string::npos,
                     "one changed source file: " + text.substr(0, 500));
        VZ_CHECK_MSG(text.find("findings:") != std::string::npos, "findings summary present");
        logf("[tier1] audit diff: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_refactor: patch dry_run ---------------------------------------
    {
        RpcReply r =
            vztest::tool_call(s, id++, "vz_refactor",
                              {{"action", "patch"},
                               {"path", "patch_me.txt"},
                               {"diff",
                                "<<<<<<< SEARCH\nold value line\n=======\nnew value line\n"
                                ">>>>>>> REPLACE"},
                               {"dry_run", true}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "patch dry_run not isError: " + text);
        VZ_CHECK_MSG(text.find("dry run, no files written") != std::string::npos,
                     "patch dry_run marker");
        VZ_CHECK_MSG(vztest::read_text(ws / "patch_me.txt").find("old value line") !=
                         std::string::npos,
                     "dry run left file untouched");
        logf("[tier1] refactor patch dry_run: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_refactor: patch real + backup ---------------------------------
    {
        RpcReply r =
            vztest::tool_call(s, id++, "vz_refactor",
                              {{"action", "patch"},
                               {"path", "patch_me.txt"},
                               {"diff",
                                "<<<<<<< SEARCH\nold value line\n=======\nnew value line\n"
                                ">>>>>>> REPLACE"},
                               {"dry_run", false}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "patch commit not isError: " + text);
        VZ_CHECK_MSG(text.find("Patch committed atomically") != std::string::npos,
                     "patch committed marker");
        VZ_CHECK_MSG(text.find("Backup:") != std::string::npos, "backup path reported");
        const std::string after = vztest::read_text(ws / "patch_me.txt");
        VZ_CHECK_MSG(after.find("new value line") != std::string::npos &&
                         after.find("old value line") == std::string::npos,
                     "file content changed");
        const std::string backups = backup_dir_files(home);
        VZ_CHECK_MSG(backups.find(".bak") != std::string::npos,
                     "backup .bak exists under ~/.vibezoo-backup: " + backups);
        // Backup must hold the original content.
        bool backup_has_old = false;
        std::error_code ec;
        const std::filesystem::path broot = home / ".vibezoo-backup";
        for (std::filesystem::recursive_directory_iterator it(broot, ec), end; !ec && it != end;
             it.increment(ec)) {
            if (it->is_regular_file(ec) &&
                vztest::read_text(it->path()).find("old value line") != std::string::npos) {
                backup_has_old = true;
            }
        }
        VZ_CHECK_MSG(backup_has_old, "backup contains original content");
        logf("[tier1] refactor patch commit: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_refactor: rename_symbol dry_run + real ------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_refactor",
                                       {{"action", "rename_symbol"},
                                        {"symbol", "targetName"},
                                        {"new_name", "renamedTarget"},
                                        {"dry_run", true}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "rename dry_run not isError: " + text);
        VZ_CHECK_MSG(text.find("dry run, no files written") != std::string::npos,
                     "rename dry_run marker");
        VZ_CHECK_MSG(vztest::read_text(ws / "rename_me.ts").find("targetName") !=
                         std::string::npos,
                     "rename dry_run left file untouched");

        r = vztest::tool_call(s, id++, "vz_refactor",
                              {{"action", "rename_symbol"},
                               {"symbol", "targetName"},
                               {"new_name", "renamedTarget"},
                               {"dry_run", false}});
        const std::string text2 = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "rename commit not isError: " + text2);
        VZ_CHECK_MSG(text2.find("Renamed `targetName`") != std::string::npos,
                     "rename committed marker");
        const std::string after = vztest::read_text(ws / "rename_me.ts");
        VZ_CHECK_MSG(after.find("renamedTarget") != std::string::npos,
                     "identifier renamed in code");
        VZ_CHECK_MSG(after.find("// targetName stays in this comment") != std::string::npos,
                     "comment untouched by rename");
        VZ_CHECK_MSG(after.find("\"targetName in a string\"") != std::string::npos,
                     "string literal untouched by rename");
        logf("[tier1] refactor rename_symbol: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_audit: file (AWS key + TODO) ----------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_audit",
                                       {{"action", "file"}, {"file_path", "audit/secrets.ts"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "audit file not isError: " + text);
        VZ_CHECK_MSG(text.find("AWS access key") != std::string::npos,
                     "AWS key flagged: " + text.substr(0, 400));
        VZ_CHECK_MSG(text.find("Maintenance marker TODO") != std::string::npos,
                     "TODO marker flagged: " + text.substr(0, 400));
        logf("[tier1] audit file: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_whiteboard: draw + read ---------------------------------------
    {
        const std::string commands =
            R"([{"type":"rect","props":{"left":10,"top":20,"width":30,"height":40,"fill":"#ff0000"}},)"
            R"({"type":"line","props":{"x1":1,"y1":2,"x2":3,"y2":4,"stroke":"#00ff00"}},)"
            R"({"type":"arrow","props":{"x1":5,"y1":6,"x2":7,"y2":8,"stroke":"#0000ff"}}])";
        RpcReply r = vztest::tool_call(s, id++, "vz_whiteboard",
                                       {{"action", "draw"}, {"commands", commands}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "whiteboard draw not isError: " + text);
        VZ_CHECK_MSG(text.find("Commands: 3") != std::string::npos, "3 draw commands accepted");

        RpcReply rr = vztest::tool_call(s, id++, "vz_whiteboard", {{"action", "read"}});
        const std::string read_text = vztest::result_text(rr);
        VZ_CHECK_MSG(!vztest::result_is_error(rr), "whiteboard read not isError");
        VZ_CHECK_MSG(read_text.find("- Source: mcp") != std::string::npos, "source round-trip");
        VZ_CHECK_MSG(read_text.find("1. **rect**") != std::string::npos, "rect listed");
        VZ_CHECK_MSG(read_text.find("left=10 top=20 width=30 height=40") != std::string::npos,
                     "rect props round-trip: " + read_text.substr(0, 600));
        VZ_CHECK_MSG(read_text.find("(x1,y1)=(1,2) -> (x2,y2)=(3,4)") != std::string::npos,
                     "line props round-trip");
        VZ_CHECK_MSG(read_text.find("(x1,y1)=(5,6) -> (x2,y2)=(7,8)") != std::string::npos,
                     "arrow props round-trip");
        // int64 ms timestamp: "(<digits> ms)"
        const std::size_t ms_pos = read_text.find(" ms)");
        bool ms_ok = false;
        if (ms_pos != std::string::npos && ms_pos > 4) {
            std::size_t p = ms_pos - 1;
            std::size_t digits = 0;
            while (p > 0 && read_text[p] >= '0' && read_text[p] <= '9') {
                ++digits;
                --p;
            }
            ms_ok = digits >= 13 && read_text[p] == '(';
        }
        VZ_CHECK_MSG(ms_ok, "timestamp rendered as epoch ms: " + read_text.substr(0, 300));
        logf("[tier1] whiteboard draw+read: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_whiteboard: canvasRaster screenshot state -> vision block -------
    {
        // 64x64 solid red JPEG, base64 data URL (extension canvasRaster shape).
        vibezoo::vision::RgbImage rgb;
        rgb.width = 64;
        rgb.height = 64;
        rgb.pixels.assign(64u * 64u * 3u, 0);
        for (std::size_t i = 0; i < 64u * 64u; ++i) rgb.pixels[i * 3] = 255;
        std::vector<std::uint8_t> jpeg;
        VZ_CHECK_MSG(vibezoo::vision::encode_jpeg(rgb, 85, jpeg) && !jpeg.empty(),
                     "64x64 red JPEG encoded");
        const std::string b64 = vibezoo::crypto::base64_encode(jpeg.data(), jpeg.size());
        const json state = {{"_source", "canvasState"},
                            {"type", "screenshot"},
                            {"image", "data:image/jpeg;base64," + b64},
                            {"width", 1280},
                            {"height", 720},
                            {"timestamp", now_ms}};
        // The spawned binary scopes the whiteboard state to its workspace root
        // (cwd), i.e. <VIBEZOO_HOME>/workspaces/<key>/whiteboard.json.
        const std::filesystem::path wb_state =
            vibezoo::storage::ipc::whiteboard_path(vibezoo::platform::path_to_utf8(ws));
        vztest::write_text(wb_state, state.dump());

        RpcReply r = vztest::tool_call(s, id++, "vz_whiteboard", {{"action", "read"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "screenshot read not isError: " + text);
        VZ_CHECK_MSG(text.find("Canvas: screenshot 1280x720") != std::string::npos,
                     "screenshot summary: " + text.substr(0, 300));
        bool has_image_block = false;
        if (r.ok && r.msg.contains("result") && r.msg["result"].contains("content")) {
            const json& content = r.msg["result"]["content"];
            if (content.is_array() && content.size() >= 2) {
                const json& block = content[1];
                has_image_block = block.value("type", "") == "image" &&
                                  block.value("mimeType", "") == "image/jpeg" &&
                                  block.value("data", "") == b64;
            }
        }
        VZ_CHECK_MSG(has_image_block, "read returns an image content block with the jpeg payload");

        // Primary vision path: the decoded screenshot is saved as a real file
        // under the workspace-scoped whiteboard directory and reported inline.
        const std::filesystem::path latest =
            vibezoo::storage::ipc::whiteboard_dir(vibezoo::platform::path_to_utf8(ws)) /
            "latest.jpg";
        VZ_CHECK_MSG(std::filesystem::exists(latest),
                     "read saved the screenshot to " + latest.string());
        VZ_CHECK_MSG(text.find("Image file:") != std::string::npos,
                     "read text reports the saved file: " + text.substr(0, 320));
        if (std::filesystem::exists(latest)) {
            VZ_CHECK_MSG(std::filesystem::file_size(latest) == jpeg.size(),
                         "saved file byte count matches the decoded jpeg");
        }

        RpcReply r_no = vztest::tool_call(s, id++, "vz_whiteboard",
                                          {{"action", "read"}, {"include_image", false}});
        const std::string text_no = vztest::result_text(r_no);
        bool text_only = false;
        if (r_no.ok && r_no.msg.contains("result") && r_no.msg["result"].contains("content")) {
            const json& content_no = r_no.msg["result"]["content"];
            text_only = content_no.is_array() && content_no.size() == 1;
        }
        VZ_CHECK_MSG(!vztest::result_is_error(r_no) && text_only,
                     "include_image=false returns text only");
        VZ_CHECK_MSG(text_no.find("Canvas: screenshot 1280x720") != std::string::npos,
                     "include_image=false keeps the text summary: " + text_no.substr(0, 300));
        logf("[tier1] whiteboard screenshot read: %lld ms\n", sw.elapsed_ms());
    }

    // ---- MCP resources: bundled search-tool-discipline skill --------------
    {
        RpcReply lr = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                {"id", id++},
                                                {"method", "resources/list"},
                                                {"params", json::object()}});
        VZ_CHECK_MSG(lr.ok && !vztest::result_is_error(lr), "resources/list succeeds");
        const json& resources = lr.msg["result"]["resources"];
        VZ_CHECK_MSG(resources.is_array() && resources.size() == 1, "exactly 1 resource listed");
        const json& res0 = resources[0];
        VZ_CHECK_MSG(res0.value("uri", "") == "skill://search-tool-discipline/SKILL.md",
                     "resource uri is the skill URI");
        VZ_CHECK_MSG(res0.value("name", "") == "search-tool-discipline", "resource name");
        VZ_CHECK_MSG(res0.value("mimeType", "") == "text/markdown", "resource mimeType");
        VZ_CHECK_MSG(res0.value("description", "").find("blind retries") != std::string::npos,
                     "resource description present");

        RpcReply rr = vztest::rpc_roundtrip(
            s, {{"jsonrpc", "2.0"},
                {"id", id++},
                {"method", "resources/read"},
                {"params", {{"uri", "skill://search-tool-discipline/SKILL.md"}}}});
        VZ_CHECK_MSG(rr.ok && !vztest::result_is_error(rr), "resources/read succeeds");
        const json& contents = rr.msg["result"]["contents"];
        VZ_CHECK_MSG(contents.is_array() && contents.size() == 1, "exactly 1 content block");
        VZ_CHECK_MSG(contents[0].value("mimeType", "") == "text/markdown", "content mimeType");
        const std::string body = contents[0].value("text", "");
        const std::vector<std::uint8_t> digest = vibezoo::crypto::sha256(body);
        VZ_CHECK_MSG(vibezoo::crypto::hex_encode(digest.data(), digest.size()) ==
                         "45bbf78653c666ea00d68df448fa444fd851379d53b1065c80b8c048d13c6061",
                     "served body SHA-256 matches the pinned spec hash");
        VZ_CHECK_MSG(body.find("vz_web(action: \"search\", query: ..., "
                               "engine: \"auto\"|\"exa\"|\"ddg\", max_results: 10)") !=
                         std::string::npos,
                     "served body carries the vz_web §15 profile");

        RpcReply bad = vztest::rpc_roundtrip(s, {{"jsonrpc", "2.0"},
                                                 {"id", id++},
                                                 {"method", "resources/read"},
                                                 {"params", {{"uri", "skill://nope/x.md"}}}});
        VZ_CHECK_MSG(bad.ok && bad.msg.contains("error") &&
                         bad.msg["error"].value("code", 0) == -32602,
                     "unknown resource uri rejected with -32602");
        logf("[tier1] mcp resources: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_inspect_file: analyze PNG -------------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_inspect_file",
                                       {{"action", "analyze"},
                                        {"file_path", "red.png"},
                                        {"ocr", false}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "inspect analyze not isError: " + text);
        VZ_CHECK_MSG(text.find("SYSTEM_VISION_REPORT_V3") != std::string::npos,
                     "SSA report present: " + text.substr(0, 300));
        logf("[tier1] inspect_file analyze: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_inspect_file: list_uploads ------------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_inspect_file",
                                       {{"action", "list_uploads"}});
        const std::string text = vztest::result_text(r);
        VZ_CHECK_MSG(!vztest::result_is_error(r), "list_uploads not isError: " + text);
        VZ_CHECK_MSG(text.find("dz_session.json") != std::string::npos,
                     "dz_session source noted: " + text.substr(0, 400));
        VZ_CHECK_MSG(text.find("photo.png") != std::string::npos,
                     "seeded upload listed: " + text.substr(0, 400));
        logf("[tier1] list_uploads: %lld ms\n", sw.elapsed_ms());
    }

    // ---- vz_web: fetch SSRF -----------------------------------------------
    {
        RpcReply r = vztest::tool_call(s, id++, "vz_web",
                                       {{"action", "fetch"}, {"url", "http://127.0.0.1:1/x"}});
        VZ_CHECK_MSG(vztest::result_is_error(r),
                     "loopback fetch rejected as isError: " + vztest::result_text(r));
        VZ_CHECK_MSG(vztest::result_text(r).find("SSRF") != std::string::npos,
                     "SSRF defense named in error: " + vztest::result_text(r));
        logf("[tier1] web fetch SSRF: %lld ms\n", sw.elapsed_ms());
    }

    // ---- FUP-006: 4 MiB stdin to a child that never reads it ---------------
    // ProcessRunner flushes stdin on a worker thread; a blocked WriteFile must
    // be cancelled/joined before any HANDLE is closed. The child blocks for
    // ~30s without reading stdin, so the run must end on its own timeout with
    // no hang and no invalid-handle failure.
    {
#ifdef _WIN32
        std::string ping = vibezoo::platform::resolve_executable("ping");
        if (ping.empty()) ping = "C:\\Windows\\System32\\ping.exe";
#else
        // POSIX: `sleep 30` is the portable blocking child (ping needs raw
        // socket privileges on some CI containers and has no -n count form).
        std::string ping = vibezoo::platform::resolve_executable("sleep");
        for (const char* candidate : {"/bin/sleep", "/usr/bin/sleep"}) {
            if (!ping.empty()) break;
            std::error_code candidate_ec;
            if (std::filesystem::exists(candidate, candidate_ec)) ping = candidate;
        }
#endif
        std::error_code ping_ec;
        const bool have_ping =
            std::filesystem::exists(vibezoo::platform::path_from_utf8(ping), ping_ec);
        VZ_CHECK_MSG(have_ping, "FUP-006 blocking-child fixture available: " + ping);
        if (have_ping) {
            vibezoo::platform::ProcessSpec spec;
            spec.command = ping;
#ifdef _WIN32
            spec.args = {"-n", "30", "127.0.0.1"};
#else
            spec.args = {"30"};
#endif
            spec.stdin_data = std::string(4 * 1024 * 1024, 'x');
            spec.timeout_ms = 1500;
            spec.max_output_bytes = 64 * 1024;
            bool threw = false;
            bool timed_out = false;
            long long ms = 0;
            try {
                vztest::Stopwatch fsw;
                const vibezoo::platform::ProcessResult res =
                    vibezoo::platform::ProcessRunner::run(spec);
                ms = fsw.elapsed_ms();
                timed_out = res.timed_out;
            } catch (const std::exception& e) {
                threw = true;
                VZ_CHECK_MSG(false, std::string("FUP-006 large-stdin run threw: ") + e.what());
            }
            if (!threw) {
                VZ_CHECK_MSG(timed_out,
                             "FUP-006 child ignoring 4 MiB stdin ends on its timeout");
                VZ_CHECK_MSG(ms < 10000,
                             "FUP-006 4 MiB stdin to a blocked child completes within 10s (" +
                                 std::to_string(ms) + " ms)");
            }
            logf("[tier1] FUP-006 large stdin: %lld ms\n", ms);
        }
    }

    // ---- teardown ---------------------------------------------------------
    {
        vztest::Stopwatch eof;
        s.close_stdin();
        long long code = -1;
        const bool exited = s.wait_exit(5000, &code);
        VZ_CHECK_MSG(exited, "serve-stdio exited after stdin EOF");
        VZ_CHECK_MSG(code == 0, "serve-stdio exit code 0");
        logf("[tier1] EOF teardown: %lld ms\n", eof.elapsed_ms());
        const std::string stderr_text = s.stderr_text();
        for (std::size_t p = 0; p < stderr_text.size();) {
            const std::size_t nl = stderr_text.find('\n', p);
            const std::string line = stderr_text.substr(
                p, nl == std::string::npos ? std::string::npos : nl - p);
            if (!line.empty() && line.find("INFO") == std::string::npos) {
                VZ_CHECK_MSG(false, "non-INFO stderr line: " + line);
            }
            if (nl == std::string::npos) break;
            p = nl + 1;
        }
    }

    return vztest::report("tier1_functional");
}
