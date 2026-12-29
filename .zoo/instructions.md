# VibeZoo Initialization Guide

VibeZoo is a single native Windows binary (`vibezoo.exe`, C++20) that serves MCP over **stdio**. There is no Python bridge, no HTTP server, no port, and no background daemon.

To initialize VibeZoo upon cloning:

1. **No server to start**: Zoo Code launches the binary itself with `vibezoo.exe serve-stdio` on demand (stdin/stdout JSON-RPC, zero ports). Never start a bridge process or open a port.
2. **Register the server (once)**: run `vibezoo.exe install --tools zoo-code`. It writes the stdio entry into Zoo Code's global `mcp_settings.json`:
   `{"mcpServers":{"vibezoo":{"command":"<path>\\vibezoo.exe","args":["serve-stdio"]}}}`
   and merges the 6 custom modes into `custom_modes.yaml`.
3. **6 MCP tools** available to the agent: `vz_code_graph`, `vz_refactor`, `vz_audit`, `vz_whiteboard`, `vz_inspect_file`, `vz_web`. These are the only VibeZoo tools — the retired Python-bridge tool names (setup helper, generic web search/fetch, feedback tool) no longer exist and must not be called.
4. **Build UI (optional)**: run `cd extension && npm install && npx tsc`.

Run `vibezoo.exe doctor --json` to verify the installation. Notify the user when ready.
