// VibeZoo native -- `vibezoo doctor [--json] [--workspace <dir>] [--zoo-settings <path>]`
// (blueprint §7.5). Strictly read-only: 9 checks, overall healthy|degraded|critical.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace vibezoo::cli {

struct DoctorOptions {
    bool json = false;
    std::filesystem::path workspace;     // defaults to the current directory
    std::filesystem::path zoo_settings;  // explicit Zoo Code mcp_settings.json path/dir
};

// Builds the full §7.5 report object (no disk writes, one 100 ms loopback probe).
nlohmann::ordered_json build_doctor_report(const DoctorOptions& opts);

// Returns 0 unless a check has status "fail" (overall "critical", exit 1).
int run_doctor(const DoctorOptions& opts);
int run_doctor_cli(const std::vector<std::string>& args);

}  // namespace vibezoo::cli
