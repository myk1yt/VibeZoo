// VibeZoo native -- vz_whiteboard handler (draw / read / capture).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "mcp/mcp_stdio.hpp"

namespace vibezoo::tools {

std::string build_screenshot_analysis(const std::vector<std::uint8_t>& png, std::string& error);

mcp::ToolResult handle_whiteboard(const mcp::json& args, mcp::ServerContext& ctx);

}  // namespace vibezoo::tools
