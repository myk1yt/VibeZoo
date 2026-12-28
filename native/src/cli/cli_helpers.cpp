// VibeZoo native -- CLI helpers implementation (blueprint §7.1).
#include "cli/cli_helpers.hpp"

#include <cstdint>
#include <cstdio>
#include <string_view>

#include "mcp/tool_schemas.hpp"
#include "storage/error_registry.hpp"
#include "version.hpp"

namespace vibezoo::cli {

namespace {

using ordered_json = nlohmann::ordered_json;

void print_json_line(const ordered_json& j) {
    const std::string text = j.dump(2, ' ', false, ordered_json::error_handler_t::replace) + "\n";
    std::fwrite(text.data(), 1, text.size(), stdout);
}

ordered_json split_actions(std::string_view csv) {
    ordered_json actions = ordered_json::array();
    while (!csv.empty()) {
        const std::size_t comma = csv.find(',');
        const std::string_view part = comma == std::string_view::npos ? csv : csv.substr(0, comma);
        const std::string trimmed = [&] {
            std::size_t b = 0;
            std::size_t e = part.size();
            while (b < e && (part[b] == ' ' || part[b] == '\t')) ++b;
            while (e > b && (part[e - 1] == ' ' || part[e - 1] == '\t')) --e;
            return std::string(part.substr(b, e - b));
        }();
        if (!trimmed.empty()) actions.push_back(trimmed);
        if (comma == std::string_view::npos) break;
        csv.remove_prefix(comma + 1);
    }
    return actions;
}

}  // namespace

ordered_json build_list_tools_json() {
    ordered_json root = ordered_json::object();
    root["version"] = VIBEZOO_VERSION;
    root["transport"] = "stdio";
    root["tool_count"] = static_cast<std::uint64_t>(mcp::kToolCount);

    const mcp::ToolRegistry& registry = mcp::ToolRegistry::instance();
    ordered_json tools = ordered_json::array();
    for (const mcp::ToolDefinition& def : mcp::kToolDefinitions) {
        const std::string name(def.name);
        const bool ready = registry.contains(name);
        ordered_json tool = ordered_json::object();
        tool["name"] = name;
        tool["status"] = ready ? "ready" : "unavailable";
        tool["actions"] = split_actions(def.actions);
        tool["summary"] = std::string(def.description);
        tools.push_back(std::move(tool));
    }
    root["tools"] = std::move(tools);
    return root;
}

int run_list_tools_cli(const std::vector<std::string>& args) {
    bool json = false;
    for (std::size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--json") {
            json = true;
        } else {
            std::fprintf(stderr, "vibezoo list-tools: unknown argument '%s'\n", args[i].c_str());
            return 2;
        }
    }
    const ordered_json root = build_list_tools_json();
    if (json) {
        print_json_line(root);
        return 0;
    }
    std::printf("vibezoo %s (transport: %s, %d tools)\n", VIBEZOO_VERSION, "stdio",
                static_cast<int>(mcp::kToolCount));
    for (const auto& tool : root.at("tools")) {
        std::string actions;
        for (const auto& action : tool.at("actions")) {
            if (!actions.empty()) actions.push_back(',');
            actions += action.get<std::string>();
        }
        std::printf("  %-18s %-11s %s\n", tool.at("name").get<std::string>().c_str(),
                    tool.at("status").get<std::string>().c_str(), actions.c_str());
    }
    return 0;
}

int run_error_cli(const std::vector<std::string>& args) {
    if (args.size() < 3 || args[2] != "mark-auto-fix") {
        std::fprintf(stderr,
                     "usage: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>\n");
        return 2;
    }

    std::string entry_id;
    bool have_id = false;
    bool have_success = false;
    bool success = false;
    for (std::size_t i = 3; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--entry-id") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "vibezoo error mark-auto-fix: missing value for --entry-id\n");
                return 2;
            }
            entry_id = args[++i];
            have_id = true;
        } else if (arg == "--success") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "vibezoo error mark-auto-fix: missing value for --success\n");
                return 2;
            }
            const std::string& value = args[++i];
            if (value == "true") {
                success = true;
            } else if (value == "false") {
                success = false;
            } else {
                std::fprintf(stderr,
                             "vibezoo error mark-auto-fix: --success expects true|false, got '%s'\n",
                             value.c_str());
                return 2;
            }
            have_success = true;
        } else {
            std::fprintf(stderr, "vibezoo error mark-auto-fix: unknown argument '%s'\n",
                         arg.c_str());
            return 2;
        }
    }
    if (!have_id || entry_id.empty() || !have_success) {
        std::fprintf(stderr,
                     "vibezoo error mark-auto-fix: --entry-id <id> and --success <true|false> are "
                     "required\n");
        return 2;
    }

    bool applied = false;
    try {
        applied = storage::ErrorRegistry::instance().mark_auto_fix(entry_id, success);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "vibezoo error mark-auto-fix: %s\n", e.what());
        return 1;
    }

    ordered_json out = ordered_json::object();
    out["ok"] = applied;
    out["entry_id"] = entry_id;
    out["auto_fix_attempted"] = applied;
    out["auto_fix_success"] = applied ? ordered_json(success) : ordered_json(nullptr);
    print_json_line(out);
    if (!applied) {
        std::fprintf(stderr, "vibezoo error mark-auto-fix: entry '%s' not found\n",
                     entry_id.c_str());
        return 1;
    }
    return 0;
}

}  // namespace vibezoo::cli
