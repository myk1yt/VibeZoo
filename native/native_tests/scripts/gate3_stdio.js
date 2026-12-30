const { spawn } = require("child_process");
const path = require("path");
// Windows builds ship native/build/vibezoo.exe and launch it through cmd.exe
// (unchanged behavior); POSIX builds ship native/build/vibezoo and spawn it
// directly with serve-stdio.
const exePath = path.join("native", "build", process.platform === "win32" ? "vibezoo.exe" : "vibezoo");
const child = process.platform === "win32"
  ? spawn("cmd.exe", ["/c", exePath, "serve-stdio"], {
      stdio: ["pipe","pipe","pipe"], windowsHide: true, cwd: process.cwd(),
    })
  : spawn(exePath, ["serve-stdio"], {
      stdio: ["pipe","pipe","pipe"], windowsHide: true, cwd: process.cwd(),
    });
let stderrBad = "", buf = ""; const replies = [];
child.stderr.on("data", d => { const s = d.toString("utf8"); if (!/INFO/i.test(s)) stderrBad += s; });
child.stdout.on("data", d => {
  buf += d.toString("utf8");
  let i;
  while ((i = buf.indexOf("\n")) >= 0) {
    const line = buf.slice(0, i); buf = buf.slice(i+1);
    if (line.includes("\r")) { console.error("CRLF!"); process.exit(3); }
    if (line.trim()) replies.push(JSON.parse(line));
  }
});
const send = o => child.stdin.write(JSON.stringify(o) + "\n");
send({jsonrpc:"2.0",id:1,method:"initialize",params:{protocolVersion:"2025-11-25",clientInfo:{name:"Roo Code",version:"3.98.0"},capabilities:{}}});
send({jsonrpc:"2.0",method:"notifications/initialized"});
send({jsonrpc:"2.0",id:2,method:"tools/list",params:{}});
send({jsonrpc:"2.0",id:3,method:"resources/list",params:{}});
send({jsonrpc:"2.0",id:4,method:"resources/templates/list",params:{}});
send({jsonrpc:"2.0",id:5,method:"tools/call",params:{name:"vz_code_graph",arguments:{action:"outline",target_path:"extension/src/extension.ts",max_tokens:400}}});
child.stdin.write("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"ping\"}\0smuggled\n");
send({jsonrpc:"2.0",id:7,method:"ping"});
let exitInfo = null; child.on("exit", (code, sig) => { exitInfo = {code, sig}; });
setTimeout(() => {
  const t0 = Date.now();
  child.stdin.end();
  child.on("exit", code => {
    const exitMs = Date.now() - t0;
    const init = replies.find(r => r.id === 1);
    const tools = (replies.find(r => r.id === 2)||{}).result?.tools || [];
    const call = replies.find(r => r.id === 5);
    const nulErr = replies.find(r => r.error && r.error.code === -32700);
    const ping = replies.find(r => r.id === 7);
    const expected = ["vz_code_graph","vz_refactor","vz_audit","vz_whiteboard","vz_inspect_file","vz_web"];
    const fail = [];
    if (init?.result?.serverInfo?.version !== "0.17.0") fail.push("serverInfo.version");
    if (tools.length !== 6) fail.push("toolcount=" + tools.length);
    for (const n of expected) if (!tools.some(t => t.name === n)) fail.push("missing " + n);
    const schemaBytes = Buffer.byteLength(JSON.stringify(tools), "utf8");
    // Exact payload regression guard: N3 schema edits moved 6842 -> 7406.
    const EXPECTED_SCHEMA_BYTES = 7517;
    if (schemaBytes !== EXPECTED_SCHEMA_BYTES)
      fail.push("schemaBytes=" + schemaBytes + " expected=" + EXPECTED_SCHEMA_BYTES);
    if (schemaBytes > 16384) fail.push("schemaBytes=" + schemaBytes);
    if (!call?.result?.content?.[0]?.text || call.result.isError) fail.push("outline");
    if (!nulErr) fail.push("nul-reject");
    if (ping?.result === undefined) fail.push("post-hostile-ping");
    if (stderrBad.length > 0) fail.push("stderr:" + stderrBad.slice(0,100));
    if (code !== 0 || exitMs > 500) fail.push("shutdown code=" + code + " ms=" + exitMs);
    process.stdout.write("GATE3 " + (fail.length ? "FAIL " + fail.join("; ") : "PASS") +
      " tools=" + tools.length + " schemaBytes=" + schemaBytes + " exitMs=" + exitMs + " stderrBytes=" + stderrBad.length + "\n");
    process.exit(fail.length ? 1 : 0);
  });
}, 1500);
setTimeout(() => { process.stdout.write("GATE3 TIMEOUT replies=" + replies.length + "\n"); process.exit(2); }, 15000).unref();
