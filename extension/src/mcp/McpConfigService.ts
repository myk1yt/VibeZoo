// VibeZoo: MCP 설정 읽기/쓰기 전담 서비스
// Canonical 6-tool stdio 엔트리만 발행한다 (§7.3, B3/B9).
// - stdio: command + args ["serve-stdio"] + env + timeout 120 + alwaysAllow(6 vz_* tools)
// - legacy 키(url/type/transport/global/autoStart/autoStartCommand/autoApprove 등) 완전 제거
// - 기존 사용자 설정 중 disabled / disabledTools / 커스텀 env 키만 보존
// - 모든 쓰기는 AtomicFs.writeJsonAtomicSync (BOM-free, sibling tmp + rename)

import * as fs from 'fs';
import * as os from 'os';
import * as path from 'path';
import { readJsonSafeSync, writeJsonAtomicSync } from '../platform/AtomicFs';
import { getGlobalMcpSettingsPath } from '../platform/VscodePaths';
import type { McpSettings, StdioMcpServerDefinition } from '../types';

/** Canonical 6 vz_* 도구 (alwaysAllow 고정값, §7.3) */
export const VZ_CANONICAL_TOOLS: readonly string[] = [
  'vz_code_graph',
  'vz_refactor',
  'vz_audit',
  'vz_whiteboard',
  'vz_inspect_file',
  'vz_web',
];

/** vibezoo 엔트리에서 반드시 제거되는 레거시 키 (§7.3 merger rule 4) */
const LEGACY_KEYS = [
  'url', 'type', 'headers', 'oauth', 'transport',
  'global', 'autoStart', 'autoStartCommand', 'autoApprove',
] as const;

/** 보존 허용 키 (canonical 외 사용자 설정) */
const PRESERVED_KEYS = ['disabled', 'disabledTools'] as const;

/**
 * VS Code UI 언어를 바이너리에 전달하기 위한 주입 지점.
 * extension activation에서 setMcpUiLanguage(vscode.env.language)로 설정한다.
 * McpConfigService는 vscode API에 의존하지 않도록 모듈 수준 주입을 사용 (테스트 무영향).
 */
let uiLanguage = 'en';
export function setMcpUiLanguage(lang: string | undefined): void {
  if (typeof lang === 'string' && lang.length > 0) uiLanguage = lang;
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
   * B3: 항상 전체 canonical 정의(항상 항상 alwaysAllow 6개 포함)로 시작하므로
   *     기존 엔트리 병합 과정에서 alwaysAllow가 누락되지 않는다.
   * B9: buildAutoStartCommand 제거 — stdio 엔트리는 더 이상 셸 런처를 참조하지 않는다.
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

    const canonical = definition ?? this.buildDefaultDefinition();

    // 기존 글로벌 설정 읽기 (없거나 깨졌으면 빈 객체)
    const existing = readJsonSafeSync<any>(globalPath) ?? {};
    const existingServers: Record<string, any> =
      existing.mcpServers && typeof existing.mcpServers === 'object'
        ? existing.mcpServers
        : {};

    // 기존 vibezoo 엔트리에서 보존할 키만 추출 (disabled / disabledTools / 커스텀 env)
    const oldEntry = existingServers[serverKey];
    const mergedDef: Record<string, any> = { ...canonical };

    if (oldEntry && typeof oldEntry === 'object') {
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
    }

    // legacy 키가 정의에 섞여 들어온 경우 최종 방어적 제거
    for (const key of LEGACY_KEYS) {
      delete mergedDef[key];
    }
    // alwaysAllow는 canonical 6개로 고정 (퇴역 도구명 자동 제거)
    mergedDef.alwaysAllow = [...VZ_CANONICAL_TOOLS];

    // vibezoo 키만 병합 (다른 사용자 정의 서버 — crow-memory 포함 — 보존)
    const merged: McpSettings = {
      mcpServers: { ...existingServers, [serverKey]: mergedDef as any },
    };

    writeJsonAtomicSync(globalPath, merged);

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

    const canonical = definition ?? this.buildDefaultDefinition();

    // 기존 설정 읽기 (파일이 없거나 깨졌으면 빈 객체)
    const existing = readJsonSafeSync<any>(zooMCPPath) ?? {};
    const existingServers: Record<string, any> =
      existing.mcpServers && typeof existing.mcpServers === 'object'
        ? existing.mcpServers
        : {};

    const mergedDef: Record<string, any> = { ...canonical };
    // legacy 키 방어적 제거
    for (const key of LEGACY_KEYS) {
      delete mergedDef[key];
    }
    mergedDef.alwaysAllow = [...VZ_CANONICAL_TOOLS];

    // vibezoo 키만 병합 (다른 사용자 정의 서버 보존)
    const merged: McpSettings = {
      mcpServers: {
        ...existingServers,
        [serverKey]: mergedDef as any,
      },
    };

    writeJsonAtomicSync(zooMCPPath, merged);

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
   * Canonical vibezoo stdio 서버 정의 생성 (§7.3 exact shape).
   * command만 JSON escape되고 shell quote는 절대 사용하지 않는다.
   * cwd/type 생략 — Zoo Code가 cwd를 workspaceFolders[0]으로 주입하고
   * command 존재로 stdio를 추론한다.
   */
  private buildDefaultDefinition(): StdioMcpServerDefinition {
    const home = process.env.VIBEZOO_HOME || path.join(os.homedir(), '.vibezoo');
    const exeName = process.platform === 'win32' ? 'vibezoo.exe' : 'vibezoo';
    return {
      command: path.join(home, 'bin', exeName),
      args: ['serve-stdio'],
      env: {
        VIBEZOO_HOME: home,
        // VS Code UI 언어 (바이너리 카탈로그에 없는 언어는 영어 폰백)
        VIBEZOO_LANG: uiLanguage,
      },
      timeout: 120,
      alwaysAllow: [...VZ_CANONICAL_TOOLS],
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
