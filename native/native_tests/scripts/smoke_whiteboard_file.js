// Live smoke: vz_whiteboard read must save the decoded canvas to
// <VIBEZOO_HOME>/whiteboard/latest.png and report the path in text.
// The whiteboard state itself is workspace-scoped: the spawned server takes
// its workspace root from cwd, so we spawn inside a sandbox workspace and
// write the state to <VIBEZOO_HOME>/workspaces/<sha256(root)>/whiteboard.json
// using the same normalization as the native workspace_key().
import { spawn } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const exe = path.resolve(
  process.argv[2] || path.join('native', 'build', process.platform === 'win32' ? 'vibezoo.exe' : 'vibezoo'),
);
const home = fs.mkdtempSync(path.join(os.tmpdir(), 'vz-wb-smoke-'));
const ws = path.join(home, 'ws');
fs.mkdirSync(ws, { recursive: true });
// The server hashes its cwd, which Windows reports in long-name form, while
// os.tmpdir() may carry an 8.3 short-name spelling (C:\Users\RUNNER~1\...) on
// CI runners — resolve the real path so both sides derive the same key.
const wsReal = fs.realpathSync.native(ws);
const norm = wsReal.replace(/\//g, '\\').replace(/\\+$/, '').toLowerCase();
const key = crypto.createHash('sha256').update(norm, 'utf8').digest('hex').slice(0, 16);
// 1x1 red PNG
const pngB64 =
  'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==';
const stateDir = path.join(home, 'workspaces', key);
fs.mkdirSync(stateDir, { recursive: true });
fs.writeFileSync(
  path.join(stateDir, 'whiteboard.json'),
  JSON.stringify({
    _source: 'canvasState',
    type: 'screenshot',
    image: 'data:image/png;base64,' + pngB64,
    width: 800,
    height: 600,
    timestamp: Date.now(),
  }),
);

const child = spawn(exe, ['serve-stdio'], {
  cwd: ws,
  // The whiteboard IPC files live under <VIBEZOO_HOME>/workspaces/<key>/ and
  // the saved image at <VIBEZOO_HOME>/whiteboard/: redirect both into the sandbox.
  env: { ...process.env, VIBEZOO_HOME: home, USERPROFILE: home },
  stdio: ['pipe', 'pipe', 'pipe'],
});
let out = '';
let err = '';
child.stdout.on('data', (d) => (out += d));
child.stderr.on('data', (d) => (err += d));

const send = (msg) => child.stdin.write(JSON.stringify(msg) + '\n');
send({ jsonrpc: '2.0', id: 1, method: 'initialize', params: {} });
await new Promise((r) => setTimeout(r, 600));
send({
  jsonrpc: '2.0',
  id: 2,
  method: 'tools/call',
  params: { name: 'vz_whiteboard', arguments: { action: 'read' } },
});
await new Promise((r) => setTimeout(r, 800));
send({
  jsonrpc: '2.0',
  id: 3,
  method: 'tools/call',
  params: {
    name: 'vz_whiteboard',
    arguments: {
      action: 'draw',
      commands: '[{"type":"rect","props":{"left":1,"top":1,"width":4,"height":4}}]',
    },
  },
});
await new Promise((r) => setTimeout(r, 800));
send({
  jsonrpc: '2.0',
  id: 4,
  method: 'tools/call',
  params: { name: 'vz_whiteboard', arguments: { action: 'capture', source: 'dropzone' } },
});
await new Promise((r) => setTimeout(r, 800));
child.stdin.end();
await new Promise((r) => setTimeout(r, 300));

const reply = out
  .split('\n')
  .filter(Boolean)
  .map((l) => {
    try { return JSON.parse(l); } catch { return null; }
  })
  .find((m) => m && m.id === 2);

const text = reply?.result?.content?.[0]?.text ?? '';
const imgBlock = reply?.result?.content?.[1];
const file = path.join(stateDir, 'whiteboard', 'latest.png');
const actionFile = path.join(stateDir, 'whiteboard-action.json');
const checks = [
  ['text reports Image file path', text.includes('Image file:') && text.includes('latest.png')],
  ['file exists on disk', fs.existsSync(file)],
  [
    'file bytes match decoded PNG',
    fs.existsSync(file) && fs.statSync(file).size === Buffer.from(pngB64, 'base64').length,
  ],
  ['image block attached', imgBlock?.type === 'image' && imgBlock?.mimeType === 'image/png'],
  [
    'draw wrote the action signal into the workspace dir',
    fs.existsSync(actionFile),
  ],
  [
    'legacy home action signal untouched',
    !fs.existsSync(path.join(home, '.vibezoo-whiteboard-action.json')),
  ],
  [
    'dropzone action signal scoped to the workspace dir',
    fs.existsSync(path.join(stateDir, 'dropzone-action.json')),
  ],
  [
    'legacy home dropzone signal untouched',
    !fs.existsSync(path.join(home, '.vibezoo-dropzone-action.json')),
  ],
  [
    'dropzone session written to workspace uploads',
    fs.existsSync(path.join(stateDir, 'uploads', 'dz_session.json')),
  ],
];
let fail = 0;
for (const [name, ok] of checks) {
  console.log((ok ? 'PASS' : 'FAIL') + ' - ' + name);
  if (!ok) fail++;
}
if (!reply) console.log('raw stdout:', out.slice(0, 500), 'stderr:', err.slice(0, 300));
fs.rmSync(home, { recursive: true, force: true });
process.exit(fail ? 1 : 0);
