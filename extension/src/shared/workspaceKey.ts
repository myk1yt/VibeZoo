// Per-workspace IPC key + VIBEZOO_HOME resolution shared by VisualVibePanels and SelfCheck.

import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import * as crypto from 'crypto';

// ── 상수 ──────────────────────────────────────────────────
// Whiteboard IPC is scoped per workspace: <VIBEZOO_HOME>/workspaces/<key>/
// where <key> = sha256(normalized root) first 16 hex chars. The normalization
// MUST match the native workspace_key() in native/src/storage/ipc_state.cpp:
// ASCII-only lowercase, backslashes, no trailing separator, realpath'd root.
export const asciiLower = (s: string): string =>
  s.replace(/[A-Z]/g, (c) => c.toLowerCase());
export const workspaceKey = (root: string): string => {
  let real = root;
  try { real = fs.realpathSync.native(root); } catch { /* keep lexical root */ }
  const norm = asciiLower(real).replace(/\//g, '\\').replace(/\\+$/, '');
  return crypto.createHash('sha256').update(norm, 'utf8').digest('hex').slice(0, 16);
};

// ── 홈 경로 ────────────────────────────────────────────────
// Native vibezoo_home() defaults to ~/.vibezoo; mirror it so the extension
// resolves the same workspaces dir even when VIBEZOO_HOME is not in the
// VS Code host environment (it is only injected into the spawned server).
export const vibezooHome = (): string => {
  const env = process.env.VIBEZOO_HOME?.trim();
  return env && env.length > 0 ? env : path.join(os.homedir(), '.vibezoo');
};
