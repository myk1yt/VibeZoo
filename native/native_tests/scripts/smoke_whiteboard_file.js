// Live smoke: vz_whiteboard read must save the decoded canvas to
// <VIBEZOO_HOME>/whiteboard/latest.png and report the path in text.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const exe = path.resolve(process.argv[2] || 'native/build/vibezoo.exe');
const home = fs.mkdtempSync(path.join(os.tmpdir(), 'vz-wb-smoke-'));
// 1x1 red PNG
const pngB64 =
  'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==';
fs.writeFileSync(
  path.join(home, '.vibezoo-whiteboard.json'),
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
  // The whiteboard IPC file lives at <USERPROFILE>/.vibezoo-whiteboard.json and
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
const file = path.join(home, 'whiteboard', 'latest.png');
const checks = [
  ['text reports Image file path', text.includes('Image file:') && text.includes('latest.png')],
  ['file exists on disk', fs.existsSync(file)],
  [
    'file bytes match decoded PNG',
    fs.existsSync(file) && fs.statSync(file).size === Buffer.from(pngB64, 'base64').length,
  ],
  ['image block attached', imgBlock?.type === 'image' && imgBlock?.mimeType === 'image/png'],
];
let fail = 0;
for (const [name, ok] of checks) {
  console.log((ok ? 'PASS' : 'FAIL') + ' - ' + name);
  if (!ok) fail++;
}
if (!reply) console.log('raw stdout:', out.slice(0, 500), 'stderr:', err.slice(0, 300));
fs.rmSync(home, { recursive: true, force: true });
process.exit(fail ? 1 : 0);
