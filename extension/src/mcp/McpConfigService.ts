// VibeZoo: MCP 설정 읽기/쓰기 전담 서비스
// Canonical 6-tool stdio 엔트리만 발행한다 (§7.3, B3/B9).
// - stdio: command + args ["serve-stdio"] + env + timeout 120 + alwaysAllow(최소 권한 기본값)
// - legacy 키(url/type/transport/global/autoStart/autoStartCommand/autoApprove 등) 완전 제거
// - FIX-070: 기존 mcp_settings.json 파싱 실패 시 절대 덮어쓰지 않음, 쓰기 전 .bak.<timestamp> 백업,
//   모든 최상위 키/타 서버/사용자 alwaysAllow(비-retired) 보존, command는 실제 해석된 바이너리 경로

import * as fs from 'fs';
import * as path from 'path';
import { isSafeConfiguredBinaryPath } from '../native/NativeBinaryManager';
import { readJsonSafeSync, writeJsonAtomicSync } from '../platform/AtomicFs';
import { getGlobalMcpSettingsPath, vibezooHome } from '../platform/VscodePaths';
import type { McpSettings, StdioMcpServerDefinition } from '../types';

/** Canonical 6 vz_* 도구 (SelfCheck 검증 목록, §7.3) */
export const VZ_CANONICAL_TOOLS: readonly string[] = [
  'vz_code_graph',
  'vz_refactor',
  'vz_audit',
  'vz_whiteboard',
  'vz_inspect_file',
  'vz_web',
];

/** 신규 엔트리의 최소 권한 기본 alwaysAllow (FIX-001: 읽기 전용 코드 분석 도구만 자동 승인) */
export const VZ_DEFAULT_ALWAYS_ALLOW: readonly string[] = ['vz_code_graph'];

/** vibezoo 엔트리에서 반드시 제거되는 레거시 키 (§7.3 merger rule 4) */
const LEGACY_KEYS = [
  'url', 'type', 'headers', 'oauth', 'transport',
  'global', 'autoStart', 'autoStartCommand', 'autoApprove',
] as const;

/** 보존 허용 키 (canonical 외 사용자 설정) */
const PRESERVED_KEYS = ['disabled', 'disabledTools'] as const;

/**
 * 퇴역 도구 이름 (native installer.cpp retired_tool_names()와 동일 목록).
 * alwaysAllow 병합 시 기존 사용자 항목 중 퇴역 도구만 제거한다.
 */
const RETIRED_TOOL_NAMES: ReadonlySet<string> = new Set([
  // Crow wrapper + preference tools
  'recall_project', 'learn_preference', 'get_preferences', 'learn_project',
  // Zoo Code redundant tools + index cache
  'search_codebase', 'embedding_health_check', 'rebuild_code_index', 'explain_code',
  'analyze_changes', 'review_pr', 'extract_patterns', 'reverse_engineer',
  'generate_tests', 'review_project', 'analyze_coverage',
  // meta-router / setup / telemetry
  'ux_coordinator', 'suggest_scenario', 'vibezoo_setup', 'vibezoo_feedback',
  // fix-loop engine
  'auto_fix_status', 'retry_build', 'check_intervention',
  // consolidated into the 6 vz_* tools
  'find_references', 'summarize_architecture', 'analyze_call_graph', 'map_dependencies',
  'apply_patch', 'refactor_across_files', 'review_code', 'draw_on_whiteboard',
  'get_whiteboard_state', 'capture_screen', 'analyze_uploaded_file',
  'aggregate_spatial_pixels', 'check_uploaded_files', 'web_search', 'fetch_page',
  // legacy subagent / bug tools
  'find_bugs', 'list_subagents', 'use_subagent',
]);

const VZ_CANONICAL_SET: ReadonlySet<string> = new Set(VZ_CANONICAL_TOOLS);

/**
 * Detect whether `existing` is exactly the pre-Wave1 default 6-tool set
 * (order-independent). Such legacy defaults are downgraded to least-privilege
 * `["vz_code_graph"]`, whereas custom user subsets are preserved.
 */
function isExactPreWave1AlwaysAllow(existing: unknown): boolean {
  if (!Array.isArray(existing) || existing.length !== VZ_CANONICAL_TOOLS.length) {
    return false;
  }
  const seen = new Set<string>();
  for (const item of existing) {
    if (typeof item !== 'string') return false;
    const tool = item.trim();
    if (!tool || !VZ_CANONICAL_SET.has(tool) || seen.has(tool)) return false;
    seen.add(tool);
  }
  return seen.size === VZ_CANONICAL_TOOLS.length;
}

/**
 * alwaysAllow 병합: 신규 기본값을 먼저 두고 기존 사용자 항목 중 비-retired 항목을 보존한다.
 * 기존 값이 정확히 pre-Wave1 기본 6종 세트면 최소 권한 기본값으로 다운그레이드한다.
 * vz_code_graph는 항상 포함된다.
 */
export function mergeAlwaysAllow(existing: unknown, base: readonly string[] = VZ_DEFAULT_ALWAYS_ALLOW): string[] {
  const effectiveExisting = isExactPreWave1AlwaysAllow(existing) ? [] : existing;
  const out: string[] = [];
  const seen = new Set<string>();
  const push = (name: unknown) => {
    if (typeof name !== 'string') return;
    const tool = name.trim();
    if (!tool || RETIRED_TOOL_NAMES.has(tool) || seen.has(tool)) return;
    seen.add(tool);
    out.push(tool);
  };
  for (const name of base) push(name);
  if (Array.isArray(effectiveExisting)) {
    for (const name of effectiveExisting) push(name);
  }
  if (!seen.has('vz_code_graph')) {
    out.unshift('vz_code_graph');
  }
  return out;
}

/**
 * VS Code UI 언어를 바이너리에 전달하기 위한 주입 지점.
 * extension activation에서 setMcpUiLanguage(vscode.env.language)로 설정한다.
 * McpConfigService는 vscode API에 의존하지 않도록 모듈 수준 주입을 사용 (테스트 무영향).
 */
let uiLanguage = 'en';
export function setMcpUiLanguage(lang: string | undefined): void {
  if (typeof lang === 'string' && lang.length > 0) uiLanguage = lang;
}

/**
 * 해석된 바이너리 경로 주입 지점 (FIX-070).
 * extension activation에서 NativeBinaryManager.getBinaryPath()로 설정한다.
 * 주입되지 않았거나 null이면 %VIBEZOO_HOME%/bin 기본 경로로 폴백한다.
 */
let binaryPathResolver: (() => string | null) | undefined;
export function setMcpBinaryPathResolver(resolver: (() => string | null) | undefined): void {
  binaryPathResolver = resolver;
}

export class McpConfigService {
  /**
   * OS별 Zoo Code global MCP 설정 파일 경로 반환.
   * `zoo-code.customStoragePath` 설정을 존중한다 (§7.3).
   */
  getGlobalMcpSettingsPath(): string {
    return getGlobalMcpSettingsPath();
  }

  /**
   * Global MCP 설정 파일 읽기 (읽기 전용, 참고 목적).
   * 파일이 없거나 파싱 실패 시 null 반환 (BOM 허용).
   */
  readGlobalMcp(): McpSettings | null {
    try {
      const globalPath = this.getGlobalMcpSettingsPath();
      if (!fs.existsSync(globalPath)) {
        return null;
      }
      const parsed = readJsonSafeSync<McpSettings>(globalPath);
      if (!parsed || typeof parsed !== 'object' || !parsed.mcpServers) {
        return null;
      }
      return parsed;
    } catch (err: any) {
      console.warn(`[McpConfigService] Global MCP 설정 읽기 실패: ${err.message}`);
      return null;
    }
  }

  /**
   * 글로벌 Zoo Code `mcp_settings.json`에 canonical stdio vibezoo 엔트리를 작성.
   *
   * FIX-070: 기존 파일이 존재하는데 JSON 파싱에 실패하면 덮어쓰지 않고 에러를 throw한다.
   * 쓰기 전 `<file>.bak.<timestamp>` 백업을 만들고 원자적으로 교체한다.
   *
   * @param serverKey - 서버 식별자 (기본: 'vibezoo')
   * @param definition - MCP 서버 정의 (생략 시 canonical stdio 기본값)
   */
  writeGlobalMcp(
    serverKey: string = 'vibezoo',
    definition?: StdioMcpServerDefinition,
  ): void {
    const globalPath = this.getGlobalMcpSettingsPath();
    const dir = path.dirname(globalPath);
    fs.mkdirSync(dir, { recursive: true });

    // 기존 글로벌 설정 읽기 — 존재하는데 깨져 있으면 절대 덮어쓰지 않는다
    const existing = this.readExistingConfigStrict(globalPath);
    const canonical = definition ?? this.buildDefaultDefinition();
    const existingServers = this.asServerMap(existing.mcpServers);

    const mergedDef = this.mergeServerEntry(existingServers[serverKey], canonical);

    // vibezoo 키만 병합 (다른 사용자 정의 서버 — crow-memory 포함 — 및 최상위 키 전부 보존)
    const merged: Record<string, any> = {
      ...existing,
      mcpServers: { ...existingServers, [serverKey]: mergedDef },
    };

    if (this.isConfigUnchanged(existing, merged)) {
      console.log(`[McpConfigService] Global MCP ${serverKey} 이미 최신 — 쓰기 스킵: ${globalPath}`);
      return;
    }

    this.backupExistingFile(globalPath);
    writeJsonAtomicSync(globalPath, merged as McpSettings);

    // mtime 갱신 → Zoo Code file watcher 강제 트리거
    try {
      const now = Date.now() / 1000;
      fs.utimesSync(globalPath, now, now);
    } catch { /* 비치명적 */ }

    console.log(`[McpConfigService] ✅ Global MCP ${serverKey} 업데이트 완료: ${globalPath}`);
  }

  /**
   * 프로젝트 `.roo/mcp.json`에 canonical stdio 엔트리를 작성.
   * 참고: §7.3/B6에 따라 vibezoo는 글로벌 설정만 사용하도록 정리되므로,
   * 확장 활성화 경로에서는 cleanProjectMcp()만 호출한다.
   *
   * @param root   - 프로젝트 루트 경로
   * @param serverKey - 서버 식별자 (기본: 'vibezoo')
   * @param definition - MCP 서버 정의
   */
  writeProjectMcp(
    root: string,
    serverKey: string = 'vibezoo',
    definition?: StdioMcpServerDefinition,
  ): void {
    const zooMCPDir = path.join(root, '.roo');
    const zooMCPPath = path.join(zooMCPDir, 'mcp.json');

    fs.mkdirSync(zooMCPDir, { recursive: true });

    const existing = this.readExistingConfigStrict(zooMCPPath);
    const canonical = definition ?? this.buildDefaultDefinition();
    const existingServers = this.asServerMap(existing.mcpServers);

    const mergedDef = this.mergeServerEntry(existingServers[serverKey], canonical);

    // vibezoo 키만 병합 (다른 사용자 정의 서버 및 최상위 키 보존)
    const merged: Record<string, any> = {
      ...existing,
      mcpServers: { ...existingServers, [serverKey]: mergedDef },
    };

    if (this.isConfigUnchanged(existing, merged)) {
      console.log(`[McpConfigService] Project MCP ${serverKey} 이미 최신 — 쓰기 스킵: ${zooMCPPath}`);
      return;
    }

    this.backupExistingFile(zooMCPPath);
    writeJsonAtomicSync(zooMCPPath, merged as McpSettings);

    // mtime 갱신 → Zoo Code file watcher 강제 트리거
    try {
      const now = Date.now() / 1000;
      fs.utimesSync(zooMCPPath, now, now);
    } catch {
      // utimes 실패는 치명적이지 않음
    }

    console.log(`[McpConfigService] ✅ .roo/mcp.json ${serverKey} 업데이트 완료: ${zooMCPPath}`);
  }

  /**
   * 기존 사용자 정의 서버를 보존하며 vibezoo 키만 병합.
   * writeProjectMcp와 동일한 동작 (별칭).
   */
  mergeProjectMcp(
    root: string,
    serverKey: string = 'vibezoo',
    definition?: StdioMcpServerDefinition,
  ): void {
    this.writeProjectMcp(root, serverKey, definition);
  }

  /**
   * 프로젝트 .roo/mcp.json에서 vibezoo 키를 제거 (shadowing 방지, §7.3 rule 8).
   * mcpServers가 빈 객체가 되어도 키는 유지한다.
   *
   * @param root      - 프로젝트 루트 경로
   * @param serverKey - 제거할 서버 식별자 (기본: 'vibezoo')
   */
  cleanProjectMcp(root: string, serverKey: string = 'vibezoo'): void {
    const mcpPath = path.join(root, '.roo', 'mcp.json');
    if (!fs.existsSync(mcpPath)) return;

    try {
      const config = readJsonSafeSync<any>(mcpPath);
      if (!config || typeof config !== 'object') return;

      if (config.mcpServers?.[serverKey]) {
        delete config.mcpServers[serverKey];
        // Zoo Code는 mcpServers 키가 비어있어도 반드시 존재해야 함
        if (Object.keys(config.mcpServers).length === 0) {
          config.mcpServers = {};  // delete 대신 빈 객체 유지
        }
        writeJsonAtomicSync(mcpPath, config);
        console.log(`[McpConfigService] ✅ .roo/mcp.json에서 ${serverKey} 제거 완료`);
      } else if (!config.mcpServers) {
        // 파일이 {}로 시작하는 경우 mcpServers 키 초기화
        config.mcpServers = {};
        writeJsonAtomicSync(mcpPath, config);
        console.log(`[McpConfigService] ✅ .roo/mcp.json에 빈 mcpServers 초기화`);
      }
    } catch (err: any) {
      console.warn(`[McpConfigService] cleanProjectMcp 실패: ${err.message}`);
    }
  }

  /**
   * 기존 설정 파일을 엄격하게 읽는다 (FIX-070).
   * 파일이 없으면 빈 객체. 존재하는데 파싱 실패/객체가 아니면 throw.
   */
  private readExistingConfigStrict(targetPath: string): Record<string, any> {
    if (!fs.existsSync(targetPath)) return {};
    const parsed = readJsonSafeSync<any>(targetPath);
    if (parsed === null || typeof parsed !== 'object' || Array.isArray(parsed)) {
      throw new Error(
        `[McpConfigService] ${targetPath} exists but is not valid JSON — refusing to overwrite it`
      );
    }
    return parsed;
  }

  private asServerMap(value: unknown): Record<string, any> {
    return value && typeof value === 'object' && !Array.isArray(value)
      ? (value as Record<string, any>)
      : {};
  }

  /**
   * 병합 결과가 기존 파일과 실질 동일하면 쓰기를 생략한다. 키 순서 무관 비교.
   * 활성화마다의 무조건 재작성은 Zoo Code의 mcp_settings.json 락과 경쟁을 일으키므로
   * (멀티 윈도우 + alwaysAllow 토글), 내용이 같을 때는 백업/쓰기/mtime 갱신 전부 스킵.
   */
  private isConfigUnchanged(existing: Record<string, any> | null, merged: Record<string, any>): boolean {
    if (!existing) return false;
    const stable = (v: unknown): string => {
      if (Array.isArray(v)) return '[' + v.map(stable).join(',') + ']';
      if (v && typeof v === 'object') {
        return '{' + Object.keys(v as Record<string, unknown>).sort()
          .map(k => JSON.stringify(k) + ':' + stable((v as Record<string, unknown>)[k])).join(',') + '}';
      }
      return JSON.stringify(v) ?? 'null';
    };
    return stable(existing) === stable(merged);
  }

  /** 기존 vibezoo 엔트리와 canonical 정의를 병합 */
  private mergeServerEntry(oldEntry: any, canonical: StdioMcpServerDefinition): Record<string, any> {
    const mergedDef: Record<string, any> = { ...canonical };
    let oldAlwaysAllow: unknown;

    if (oldEntry && typeof oldEntry === 'object' && !Array.isArray(oldEntry)) {
      for (const key of PRESERVED_KEYS) {
        if (oldEntry[key] !== undefined) {
          mergedDef[key] = oldEntry[key];
        }
      }
      // 커스텀 env 키 보존 (EXA_API_KEY, VIBEZOO_VISION_URL, 사용자 지정 VIBEZOO_LANG 등).
      // VIBEZOO_HOME은 항상 canonical 경로를 사용 (레거시 경로 잔존 방지).
      const canonicalEnv = canonical.env ?? {};
      const oldEnv = oldEntry.env && typeof oldEntry.env === 'object' ? oldEntry.env : {};
      const env: Record<string, any> = { ...canonicalEnv };
      for (const [k, v] of Object.entries(oldEnv)) {
        if (k === 'VIBEZOO_HOME') continue;
        env[k] = v;
      }
      mergedDef.env = env;
      oldAlwaysAllow = oldEntry.alwaysAllow;
    }

    // legacy 키가 정의에 섞여 들어온 경우 최종 방어적 제거
    for (const key of LEGACY_KEYS) {
      delete mergedDef[key];
    }
    // alwaysAllow: 신규 기본값 + 기존 비-retired 사용자 항목 보존 (+ vz_code_graph 보장)
    const canonicalAllow = Array.isArray(canonical.alwaysAllow) && canonical.alwaysAllow.length > 0
      ? canonical.alwaysAllow
      : VZ_DEFAULT_ALWAYS_ALLOW;
    mergedDef.alwaysAllow = mergeAlwaysAllow(oldAlwaysAllow, canonicalAllow);

    return mergedDef;
  }

  /** 쓰기 전 `<file>.bak.<timestamp>` 백업 생성 */
  private backupExistingFile(targetPath: string): string | null {
    if (!fs.existsSync(targetPath)) return null;
    const stamp = new Date().toISOString().replace(/[:.]/g, '-');
    let backupPath = `${targetPath}.bak.${stamp}`;
    let attempt = 1;
    while (fs.existsSync(backupPath)) {
      backupPath = `${targetPath}.bak.${stamp}.${attempt++}`;
    }
    fs.copyFileSync(targetPath, backupPath);
    // Prune: keep at most 10 backups per target so activation-time syncs
    // cannot accumulate .bak files indefinitely.
    try {
      const dir = path.dirname(targetPath);
      const prefix = path.basename(targetPath) + '.bak.';
      const olds = fs.readdirSync(dir)
        .filter((f) => f.startsWith(prefix))
        .map((f) => ({ f, t: fs.statSync(path.join(dir, f)).mtimeMs }))
        .sort((a, b) => b.t - a.t);
      for (const { f } of olds.slice(10)) {
        fs.unlinkSync(path.join(dir, f));
      }
    } catch { /* pruning is best-effort */ }
    return backupPath;
  }

  /**
   * Canonical vibezoo stdio 서버 정의 생성 (§7.3 exact shape).
   * command만 JSON escape되고 shell quote는 절대 사용하지 않는다.
   * cwd/type 생략 — Zoo Code가 cwd를 workspaceFolders[0]으로 주입하고
   * command 존재로 stdio를 추론한다.
   * FIX-070: command는 NativeBinaryManager.getBinaryPath()로 해석된 실제 경로를 사용한다.
   */
  private buildDefaultDefinition(): StdioMcpServerDefinition {
    const home = vibezooHome();
    const exeName = process.platform === 'win32' ? 'vibezoo.exe' : 'vibezoo';
    let command = path.join(home, 'bin', exeName);
    try {
      const resolved = binaryPathResolver?.();
      if (typeof resolved === 'string') {
        const trimmed = resolved.trim();
        if (isSafeConfiguredBinaryPath(trimmed)) {
          command = trimmed;
        } else if (trimmed.length > 0) {
          console.warn(`[McpConfigService] Ignoring unsafe resolved binary path: ${trimmed}`);
        }
      }
    } catch {
      // 리졸버 실패 시 기본 경로 사용
    }
    return {
      command,
      args: ['serve-stdio'],
      env: {
        VIBEZOO_HOME: home,
        // VS Code UI 언어 (바이너리 카탈로그에 없는 언어는 영어 폰백)
        VIBEZOO_LANG: uiLanguage,
      },
      timeout: 120,
      alwaysAllow: [...VZ_DEFAULT_ALWAYS_ALLOW],
    };
  }

  /**
   * 현재 설정 기반 글로벌 상태 로깅.
   * SelfCheck 등에서 사용.
   */
  logGlobalStatus(): void {
    const global = this.readGlobalMcp();
    if (global?.mcpServers?.vibezoo) {
      const existing = global.mcpServers.vibezoo as any;
      console.log(
        `[McpConfigService] Global MCP에 vibezoo 등록됨: ${existing.command ?? existing.url ?? '?'} (stdio)`,
      );
    } else {
      console.log('[McpConfigService] Global MCP에 vibezoo 미등록');
    }
  }
}
