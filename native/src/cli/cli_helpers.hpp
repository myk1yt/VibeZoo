// VibeZoo native -- CLI helpers: `list-tools --json` and `error mark-auto-fix`
// (blueprint §7.1).
#pragma once

#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace vibezoo::cli {

// {"version","transport":"stdio","tool_count":6,"tools":[{name,status,ready,actions,summary}]}
nlohmann::ordered_json build_list_tools_json();

int run_list_tools_cli(const std::vector<std::string>& args);
int run_error_cli(const std::vector<std::string>& args);

}  // namespace vibezoo::cli
