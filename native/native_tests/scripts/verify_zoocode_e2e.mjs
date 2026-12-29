#!/usr/bin/env node
// Gate 4 (blueprint §10): real @modelcontextprotocol/sdk@1.32.2 Zoo Code SDK
// parity smoke against the INSTALLED vibezoo.exe. Zero npm dependencies:
// the SDK is resolved via VIBEZOO_MCP_SDK_DIR, extension/node_modules,
// standard Node resolution (NODE_PATH), or a sibling ZooCode pnpm store,
// and loaded via createRequire. Exit codes: 0 pass, 1 fail, 77 skip.
//
// Run from the VibeZoo repo root:
//   node native/native_tests/scripts/verify_zoocode_e2e.mjs
// Env overrides: VIBEZOO_MCP_SDK_DIR, VIBEZOO_E2E_EXE, VIBEZOO_E2E_SETTINGS,
//                VIBEZOO_E2E_ALLOW_SKIP=1 (local-only skip when SDK is absent).

import { execFile } from "node:child_process";
import { createRequire } from "node:module";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..", "..", "..");

function fail(message) {
  console.error(`[verify_zoocode_e2e] FAIL: ${message}`);
  process.exit(1);
}

function skip(message) {
  console.log(`[verify_zoocode_e2e] SKIP (77): ${message}`);
  process.exit(77);
}

// ---- 1. Resolve @modelcontextprotocol/sdk (portable, no hardcoded drive) ---
function resolveSdkDir() {
  // 1. Explicit env override
  if (process.env.VIBEZOO_MCP_SDK_DIR) {
    const explicit = path.resolve(process.env.VIBEZOO_MCP_SDK_DIR);
    if (fs.existsSync(path.join(explicit, "package.json"))) return explicit;
  }
  // 2. Repo extension/node_modules
  const extSdk = path.join(repoRoot, "extension", "node_modules", "@modelcontextprotocol", "sdk");
  if (fs.existsSync(path.join(extSdk, "package.json"))) return extSdk;
  // 3. Standard Node module resolution (supports NODE_PATH)
  try {
    const req = createRequire(import.meta.url);
    const pkgPath = req.resolve("@modelcontextprotocol/sdk/package.json");
    return path.dirname(pkgPath);
  } catch {
    // fall through to optional sibling pnpm store
  }
  // 4. Optional sibling ZooCode pnpm store (relative, no hardcoded drive letter)
  const siblingPnpmRoot = path.resolve(repoRoot, "..", "ZooCode", "node_modules", ".pnpm");
  try {
    const entries = fs.readdirSync(siblingPnpmRoot);
    const match = entries
      .filter((e) => e.startsWith("@modelcontextprotocol+sdk@1.32.2"))
      .sort()
      .pop();
    if (match) {
      const dir = path.join(siblingPnpmRoot, match, "node_modules", "@modelcontextprotocol", "sdk");
      if (fs.existsSync(path.join(dir, "package.json"))) return dir;
    }
  } catch {
    // sibling store absent
  }
  return null;
}

const sdkDir = resolveSdkDir();
if (!sdkDir) {
  const msg =
    "@modelcontextprotocol/sdk not found. Run `npm ci` in extension/, set VIBEZOO_MCP_SDK_DIR, or ensure NODE_PATH includes it.";
  if (!process.env.CI && process.env.VIBEZOO_E2E_ALLOW_SKIP === "1") {
    skip(msg);
  }
  fail(msg);
}

let Client;
let StdioClientTransport;
try {
  const require = createRequire(path.join(sdkDir, "package.json"));
  // Directory require can fail on this SDK's exports map; fall back to the
  // CJS client entry (verified present in @modelcontextprotocol/sdk@1.32.2).
  let sdk;
  let stdio;
  try {
    sdk = require(sdkDir);
    stdio = sdk;
  } catch {
    sdk = require(path.join(sdkDir, "dist", "cjs", "client", "index.js"));
    stdio = require(path.join(sdkDir, "dist", "cjs", "client", "stdio.js"));
  }
  Client = sdk.Client;
  StdioClientTransport = stdio.StdioClientTransport;
} catch (err) {
  skip(`cannot load SDK from ${sdkDir}: ${err.message}`);
}
if (!Client || !StdioClientTransport) skip("SDK loaded but Client/StdioClientTransport missing");

// ---- 2. Locate the installed binary + real profile settings ---------------
const exe =
  process.env.VIBEZOO_E2E_EXE ||
  path.join(os.homedir(), ".vibezoo", "bin", "vibezoo.exe");
if (!fs.existsSync(exe)) fail(`installed binary missing: ${exe}`);

const settingsPath =
  process.env.VIBEZOO_E2E_SETTINGS ||
  path.join(
    process.env.APPDATA || "",
    "Code",
    "User",
    "globalStorage",
    "zoocodeorganization.zoo-code",
    "settings",
    "mcp_settings.json"
  );
if (!fs.existsSync(settingsPath)) fail(`mcp_settings.json missing: ${settingsPath}`);

const settings = JSON.parse(fs.readFileSync(settingsPath, "utf8"));
const entry = settings?.mcpServers?.vibezoo;
if (!entry) fail("mcpServers.vibezoo entry missing");
if (typeof entry.command !== "string" || !entry.command.toLowerCase().endsWith("vibezoo.exe")) {
  fail(`entry.command is not vibezoo.exe: ${JSON.stringify(entry.command)}`);
}
if (!Array.isArray(entry.args) || entry.args.length !== 1 || entry.args[0] !== "serve-stdio") {
  fail(`entry.args must be ["serve-stdio"]: ${JSON.stringify(entry.args)}`);
}
const expectedTools = [
  "vz_code_graph",
  "vz_refactor",
  "vz_audit",
  "vz_whiteboard",
  "vz_inspect_file",
  "vz_web",
];
// Least-privilege policy (FUP-008): default alwaysAllow includes only
// read-only vz_code_graph; any subset of the 6 active tools containing
// vz_code_graph is accepted, without requiring all 6 tools.
const alwaysAllow = entry.alwaysAllow;
if (!Array.isArray(alwaysAllow) || !alwaysAllow.includes("vz_code_graph")) {
  fail(`alwaysAllow must include vz_code_graph: ${JSON.stringify(alwaysAllow)}`);
}
for (const name of alwaysAllow) {
  if (typeof name !== "string" || !expectedTools.includes(name)) {
    fail(`alwaysAllow contains unexpected or retired tool: ${JSON.stringify(name)}`);
  }
}
for (const legacy of ["url", "type", "transport", "headers", "oauth"]) {
  if (legacy in entry) fail(`legacy key ${legacy} present in vibezoo entry`);
}
console.log("[verify_zoocode_e2e] mcp_settings.json vibezoo entry shape OK");

// ---- 3. Connect + assertions ---------------------------------------------
const EXPECTED = new Set(expectedTools);

function assertNoFormatFields(schema, where) {
  if (schema && typeof schema === "object") {
    if (!Array.isArray(schema) && "format" in schema) {
      fail(`invalid OpenAI 'format' field at ${where}`);
    }
    for (const [key, value] of Object.entries(schema)) {
      assertNoFormatFields(value, `${where}.${key}`);
    }
  }
}

async function main() {
  const listPids = async () => {
    const { stdout: out } = await new Promise((resolve, reject) => {
      execFile(
        "tasklist",
        ["/FI", "IMAGENAME eq vibezoo.exe", "/FO", "CSV", "/NH"],
        { windowsHide: true },
        (err, o) => (err ? reject(err) : resolve({ stdout: o }))
      );
    });
    return new Set(
      out
        .split(/\r?\n/)
        .filter((line) => line.toLowerCase().includes("vibezoo.exe"))
        .map((line) => (line.match(/"vibezoo\.exe","(\d+)"/i) || [])[1])
        .filter(Boolean)
    );
  };
  const beforePids = await listPids();
  const transport = new StdioClientTransport({
    command: exe,
    args: ["serve-stdio"],
    cwd: repoRoot,
    env: process.env,
    stderr: "pipe",
  });
  // FIX-006 DoD: strict-capabilities client. Without capabilities.tools in
  // the initialize result, connect()/listTools() throws before any assertion
  // below can run -- this is the hard gate for strict MCP SDK clients.
  const client = new Client(
    { name: "verify-zoocode-e2e", version: "0.17.0" },
    { enforceStrictCapabilities: true }
  );

  const connectStart = Date.now();
  await client.connect(transport);
  const connectMs = Date.now() - connectStart;
  if (connectMs >= 500) fail(`connect took ${connectMs} ms (must be < 500 ms)`);
  console.log(`[verify_zoocode_e2e] connect ${connectMs} ms`);

  // FIX-006: the initialize result must declare capabilities.tools (and the
  // prompts/resources the server actually answers).
  const caps = client.getServerCapabilities();
  if (!caps || typeof caps !== "object") {
    fail(`initialize result.capabilities missing: ${JSON.stringify(caps)}`);
  }
  if (!("tools" in caps)) {
    fail(`initialize result.capabilities.tools missing: ${JSON.stringify(caps)}`);
  }
  if (!("prompts" in caps)) {
    fail(`initialize result.capabilities.prompts missing: ${JSON.stringify(caps)}`);
  }
  if (!("resources" in caps)) {
    fail(`initialize result.capabilities.resources missing: ${JSON.stringify(caps)}`);
  }
  console.log("[verify_zoocode_e2e] initialize capabilities.tools/prompts/resources present");

  const instructions = client.getInstructions();
  if (typeof instructions !== "string" || instructions.trim().length === 0) {
    fail("getInstructions() is empty");
  }

  // Hard assertion: with enforceStrictCapabilities this throws
  // "Server does not support tools (required for tools/list)" if the
  // capability is absent; the length check below is not optional either.
  let tools;
  try {
    ({ tools } = await client.listTools());
  } catch (err) {
    fail(`listTools() failed under enforceStrictCapabilities: ${err && err.message}`);
  }
  if (!Array.isArray(tools) || tools.length !== 6) {
    fail(`listTools returned ${tools && tools.length} tools (expected 6)`);
  }
  const names = new Set(tools.map((t) => t.name));
  if (names.size !== 6 || [...EXPECTED].some((n) => !names.has(n))) {
    fail(`tool names mismatch: ${[...names].join(", ")}`);
  }
  for (const tool of tools) {
    if (tool.inputSchema?.type !== "object") {
      fail(`${tool.name} inputSchema.type != "object"`);
    }
    if (tool.inputSchema?.additionalProperties !== false) {
      fail(`${tool.name} inputSchema.additionalProperties != false`);
    }
    assertNoFormatFields(tool.inputSchema, tool.name);
  }
  console.log("[verify_zoocode_e2e] 6 tools, schema shape OK");

  const deps = await client.callTool({
    name: "vz_code_graph",
    arguments: { action: "dependencies" },
  });
  if (deps.isError === true) {
    fail(`vz_code_graph dependencies isError: ${JSON.stringify(deps.content).slice(0, 300)}`);
  }

  const diff = await client.callTool({ name: "vz_audit", arguments: { action: "diff" } });
  if (diff.isError === true) {
    fail(`vz_audit diff isError: ${JSON.stringify(diff.content).slice(0, 300)}`);
  }

  const web = await client.callTool({
    name: "vz_web",
    arguments: { action: "fetch", url: "http://127.0.0.1:9027/health" },
  });
  if (web.isError !== true) {
    fail("vz_web fetch of 127.0.0.1:9027 must return isError=true (SSRF)");
  }
  console.log("[verify_zoocode_e2e] tools/call assertions OK");

  await transport.close();

  // ---- 4. No lingering vibezoo.exe processes ------------------------------
  // A live Zoo Code instance legitimately holds its own long-lived stdio
  // connections to the freshly installed server, so a blanket "0 processes"
  // check false-fails on a real dev box. Snapshot before connect and assert
  // the test's own transport left nothing behind.
  await new Promise((resolve) => setTimeout(resolve, 500));
  const after = await listPids();
  const spawnedByTest = [...after].filter((pid) => !beforePids.has(pid));
  if (spawnedByTest.length > 0) {
    fail(`lingering vibezoo.exe processes spawned by this test: ${spawnedByTest.join(", ")}`);
  }
  if (beforePids.size > 0) {
    console.log(`[verify_zoocode_e2e] note: ${beforePids.size} pre-existing vibezoo.exe (Zoo Code live connections) excluded from zombie check`);
  }

  console.log("[verify_zoocode_e2e] PASS: SDK parity, SSRF, clean shutdown, 0 test-spawned zombies");
  process.exit(0);
}

main().catch((err) => fail(err && err.stack ? err.stack : String(err)));
