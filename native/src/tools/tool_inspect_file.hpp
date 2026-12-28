// VibeZoo native -- vz_inspect_file handler (list_uploads / analyze).
#pragma once

#include "mcp/mcp_stdio.hpp"

namespace vibezoo::tools {

mcp::ToolResult handle_inspect_file(const mcp::json& args, mcp::ServerContext& ctx);

}  // namespace vibezoo::tools
