#pragma once

#include <functional>
#include <string_view>

#include "mcp/mcp_stdio.hpp"

namespace vibezoo::tools {

mcp::ToolResult handle_code_graph(const mcp::json& args, mcp::ServerContext& ctx);

}  // namespace vibezoo::tools
