#pragma once

#include "mcp/mcp_stdio.hpp"

namespace vibezoo::tools {

mcp::ToolResult handle_audit(const mcp::json& args, mcp::ServerContext& ctx);

}  // namespace vibezoo::tools
