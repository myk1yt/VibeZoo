// VibeZoo: Cross-platform atomic JSON file writes.
// Sibling temp file + rename with OneDrive-aware backoff (§8.2 contract).

import * as fs from 'fs';
import * as path from 'path';

/** 5× backoff delays (ms) for EPERM/EBUSY/EACCES rename retries (OneDrive/AV locks). */
const BACKOFF_MS = [20, 40, 80, 160, 320];

const RETRY_CODES = new Set(['EPERM', 'EBUSY', 'EACCES']);

let seq = 0;

function tempPathFor(target: string): string {
  seq += 1;
  return `${target}.tmp.${process.pid}.${seq}`;
}

function isRetryable(err: NodeJS.ErrnoException): boolean {
  return RETRY_CODES.has(err.code ?? '');
}

function renameWithBackoffSync(tempPath: string, target: string): void {
  let lastErr: NodeJS.ErrnoException | null = null;
  for (let attempt = 0; attempt <= BACKOFF_MS.length; attempt++) {
    try {
      fs.renameSync(tempPath, target);
      return;
    } catch (err: any) {
      lastErr = err;
      if (!isRetryable(err) || attempt === BACKOFF_MS.length) break;
      const wait = BACKOFF_MS[attempt];
      const until = Date.now() + wait;
      while (Date.now() < until) { /* sync sleep for sync API */ }
    }
  }
  try { fs.unlinkSync(tempPath); } catch { /* best effort */ }
  throw lastErr ?? new Error(`renameSync failed: ${tempPath} -> ${target}`);
}

async function renameWithBackoff(tempPath: string, target: string): Promise<void> {
  let lastErr: NodeJS.ErrnoException | null = null;
  for (let attempt = 0; attempt <= BACKOFF_MS.length; attempt++) {
    try {
      await fs.promises.rename(tempPath, target);
      return;
    } catch (err: any) {
      lastErr = err;
      if (!isRetryable(err) || attempt === BACKOFF_MS.length) break;
      await new Promise((resolve) => setTimeout(resolve, BACKOFF_MS[attempt]));
    }
  }
  try { await fs.promises.unlink(tempPath); } catch { /* best effort */ }
  throw lastErr ?? new Error(`rename failed: ${tempPath} -> ${target}`);
}

function writeTempSync(target: string, text: string): string {
  const tempPath = tempPathFor(target);
  fs.mkdirSync(path.dirname(target), { recursive: true });
  fs.writeFileSync(tempPath, text, 'utf-8');
  return tempPath;
}

async function writeTemp(target: string, text: string): Promise<string> {
  const tempPath = tempPathFor(target);
  await fs.promises.mkdir(path.dirname(target), { recursive: true });
  await fs.promises.writeFile(tempPath, text, 'utf-8');
  return tempPath;
}

/**
 * Atomic JSON write (sync). Serializes `data`, writes to a sibling
 * `.tmp.<pid>.<seq>` file, then renames over the target.
 */
export function writeJsonAtomicSync(target: string, data: unknown): void {
  const text = JSON.stringify(data, null, 2);
  const tempPath = writeTempSync(target, text);
  renameWithBackoffSync(tempPath, target);
}

/** Atomic JSON write (async). Same contract as the sync variant. */
export async function writeJsonAtomic(target: string, data: unknown): Promise<void> {
  const text = JSON.stringify(data, null, 2);
  const tempPath = await writeTemp(target, text);
  await renameWithBackoff(tempPath, target);
}

/** Default read cap for IPC JSON files (16 MiB). */
export const DEFAULT_MAX_JSON_BYTES = 16 * 1024 * 1024;

/**
 * Read and parse JSON, tolerating a UTF-8 BOM and returning `null` on any
 * read/parse failure (never throws). Files larger than `maxBytes` are refused
 * before parsing so a local process cannot OOM the extension host by writing a
 * huge IPC file into the watched home directory.
 */
export function readJsonSafeSync<T = unknown>(
  target: string,
  maxBytes: number = DEFAULT_MAX_JSON_BYTES,
): T | null {
  try {
    if (fs.statSync(target).size > maxBytes) {
      console.warn(`[VibeZoo] readJsonSafeSync: refused ${target} (> ${maxBytes} bytes)`);
      return null;
    }
    let raw = fs.readFileSync(target, 'utf-8');
    if (raw.length > maxBytes) {
      console.warn(`[VibeZoo] readJsonSafeSync: refused ${target} (> ${maxBytes} chars)`);
      return null;
    }
    if (raw.charCodeAt(0) === 0xFEFF) {
      raw = raw.slice(1);
    }
    return JSON.parse(raw) as T;
  } catch {
    return null;
  }
}
