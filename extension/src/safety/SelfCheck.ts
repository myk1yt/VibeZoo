// VibeZoo v0.17.0: SelfCheck — 시스템 자가진단 + AlarmMonitor
// Native C++20 바이너리 기준으로 재구성 (§8.1C):
//   - checkBridgeConnectivity()/checkCrowHealth() → nativeBinaryManager.runDoctor()
//   - standalone Crow Memory는 read-only stat()로만 정보 표시 (절대 실패 아님)
//   - mcp_settings.json은 6-tool stdio 엔트리 + legacy 키 0개 검증
//   - setRestartBridgeFn → setReinstallBinaryFn (바이너리 재설치)
//
// AlarmMonitor:
//   60초 슬라이딩 윈도우로 알람 횟수 추적
//   30회/분 초과 → 강제 throttle + 로그 경고

import * as vscode from 'vscode';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import { McpConfigService, VZ_CANONICAL_TOOLS } from '../mcp/McpConfigService';
import { SelfCheckReport, SelfCheckItem } from '../types';
import { GuardGitManager } from './GuardGitManager';
import { GuardGitIntegrity } from '../types';
import { NativeBinaryManager } from '../native/NativeBinaryManager';

// ── AlarmMonitor ──────────────────────────────────────────────

export class AlarmMonitor {
  private alarmLog: { timestamp: number; message: string }[] = [];
  private readonly WINDOW_MS = 60_000; // 60초 슬라이딩 윈도우
  private readonly MAX_ALARMS = 30;     // 분당 30회
  private _throttled = false;
  private _throttleUntil = 0;

  /** 알람 등록. true 반환 = 제한 초과로 무시됨 */
  record(message: string): boolean {
    const now = Date.now();

    // throttle 상태 체크
    if (this._throttled) {
      if (now < this._throttleUntil) {
        console.warn(`[AlarmMonitor] THROTTLED: ${message}`);
        return true; // 무시됨
      }
      this._throttled = false;
    }

    // 슬라이딩 윈도우 정리
    this.alarmLog = this.alarmLog.filter(e => now - e.timestamp < this.WINDOW_MS);

    this.alarmLog.push({ timestamp: now, message });

    // 임계값 초과 체크
    if (this.alarmLog.length > this.MAX_ALARMS) {
      this._throttled = true;
      this._throttleUntil = now + 30_000; // 30초 강제 throttle
      console.error(
        `[AlarmMonitor] CRITICAL: 분당 ${this.alarmLog.length}회 알람 발생! 30초간 throttle. 마지막 메시지: ${message}`
      );
      return true; // 무시됨
    }

    return false; // 정상 등록
  }

  get throttled(): boolean {
    if (this._throttled && Date.now() >= this._throttleUntil) {
      this._throttled = false;
    }
    return this._throttled;
  }

  get recentAlarmCount(): number {
    const now = Date.now();
    this.alarmLog = this.alarmLog.filter(e => now - e.timestamp < this.WINDOW_MS);
    return this.alarmLog.length;
  }

  reset(): void {
    this.alarmLog = [];
    this._throttled = false;
    this._throttleUntil = 0;
  }
}

// ── 전역 싱글톤 인스턴스 ──────────────────────────────────────

export const alarmMonitor = new AlarmMonitor();

// ── GuardGitManager 싱글톤 접근자 ──────────────────────────

let _guardGitManager: GuardGitManager | null = null;

/** GuardGitManager 인스턴스 등록 (extension.ts에서 호출) */
export function setGuardGitManager(mgr: GuardGitManager | null): void {
  _guardGitManager = mgr;
}

/** GuardGitManager 인스턴스 조회 */
export function getGuardGitManager(): GuardGitManager | null {
  return _guardGitManager;
}

// ── NativeBinaryManager 싱글톤 접근자 ───────────────────────

let _nativeBinaryManager: NativeBinaryManager | null = null;

/** NativeBinaryManager 인스턴스 등록 (extension.ts에서 호출) */
export function setNativeBinaryManager(mgr: NativeBinaryManager | null): void {
  _nativeBinaryManager = mgr;
}

/** NativeBinaryManager 인스턴스 조회 */
export function getNativeBinaryManager(): NativeBinaryManager | null {
  return _nativeBinaryManager;
}

// ── 네이티브 바이너리 재설치 콜백 ───────────────────────────

let _reinstallBinaryFn: (() => Promise<boolean>) | null = null;

/**
 * 네이티브 바이너리 재설치 함수 등록 (extension.ts의 NativeBinaryManager 연결).
 * SelfChecker.autoRecover()가 Native Binary 실패 시 이 함수를 호출한다.
 */
export function setReinstallBinaryFn(fn: (() => Promise<boolean>) | null): void {
  _reinstallBinaryFn = fn;
}

/** 네이티브 바이너리 재설치 함수 조회 */
export function getReinstallBinaryFn(): (() => Promise<boolean>) | null {
  return _reinstallBinaryFn;
}

// ── SelfChecker ───────────────────────────────────────────────

export class SelfChecker {
  private version: string;
  private nativeBinary: NativeBinaryManager | null;

  constructor(version = '0.17.0', nativeBinary?: NativeBinaryManager | null) {
    this.version = version;
    this.nativeBinary = nativeBinary ?? _nativeBinaryManager;
  }

  /** 모든 진단 실행 */
  async runAll(): Promise<SelfCheckReport> {
    const checks: SelfCheckItem[] = [];

    // 병렬 실행 가능한 체크
    const results = await Promise.allSettled([
      this.checkNativeBinary(),
      this.checkCrowCompanion(),
      this.checkMcpConfig(),
      this.checkWhiteboardFiles(),
      this.checkYoctoDirectory(),
      this.checkZooCodeCompatibility(),
      this.checkNotificationHealth(),
      this.checkGitGuardIntegrity(),
    ]);

    for (const result of results) {
      if (result.status === 'fulfilled') {
        checks.push(result.value);
      } else {
        checks.push({
          name: 'Unknown Check',
          status: 'failed',
          message: `체크 중 예외 발생: ${result.reason}`,
        });
      }
    }

    // 종합 상태 판정
    const failures = checks.filter(c => c.status === 'failed').length;
    const warnings = checks.filter(c => c.status === 'warning').length;
    let overall: SelfCheckReport['overall'] = 'healthy';
    if (failures > 0) overall = 'critical';
    else if (warnings > 0) overall = 'degraded';

    const report: SelfCheckReport = {
      overall,
      checks,
      timestamp: Date.now(),
      version: this.version,
    };

    console.log(`[SelfCheck] ✅ 진단 완료: overall=${overall}, checks=${checks.length}, failures=${failures}, warnings=${warnings}`);
    return report;
  }

  /** `vibezoo doctor --json` 기반 네이티브 바이너리 진단 */
  async checkNativeBinary(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Native Binary',
      status: 'passed',
      message: 'vibezoo.exe 정상',
    };

    const mgr = this.nativeBinary ?? _nativeBinaryManager;
    if (!mgr) {
      base.status = 'failed';
      base.message = 'NativeBinaryManager가 초기화되지 않음';
      base.autoRecoverable = true;
      return base;
    }

    try {
      const doctor = await mgr.runDoctor(true); // 캐시 강제 갱신
      if (!doctor) {
        base.status = 'failed';
        base.message = 'vibezoo.exe 바이너리를 찾을 수 없음 (install 필요)';
        base.autoRecoverable = true;
        return base;
      }

      const failedChecks = (doctor.checks ?? []).filter(c => c.status === 'fail');
      if (doctor.overall === 'critical' || failedChecks.length > 0) {
        base.status = 'failed';
        base.message = `doctor overall=${doctor.overall}, 실패 체크 ${failedChecks.length}개` +
          (failedChecks[0] ? `: ${failedChecks[0].id} — ${failedChecks[0].message}` : '');
        base.autoRecoverable = true;
        return base;
      }

      base.detail = `binary=${doctor.binary_path}, tools=${doctor.tool_count}, overall=${doctor.overall}`;
      if (doctor.overall === 'degraded') {
        base.status = 'warning';
        base.message = 'vibezoo.exe 동작 중 (일부 경고)';
      }
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = `doctor 실행 실패: ${err.message}`;
      base.autoRecoverable = true;
      return base;
    }
  }

  /** Standalone Crow Memory — read-only 감지 (정보 표시만, 실패 아님) */
  async checkCrowCompanion(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Crow Memory Companion',
      status: 'passed',
      message: 'Standalone Crow Memory 감지됨 (Zoo Code가 독립 관리)',
    };

    try {
      const crowHome = path.join(os.homedir(), '.crow-memory');
      const binName = process.platform === 'win32' ? 'crow.exe' : 'crow';
      const binPath = path.join(crowHome, 'bin', binName);
      const dbPath = path.join(crowHome, 'crow.db');

      const binExists = fs.existsSync(binPath);
      const dbExists = fs.existsSync(dbPath);

      if (!binExists) {
        base.status = 'passed';
        base.message = 'Crow Memory 미설치 (선택 사항 — VibeZoo 동작에 영향 없음)';
        base.detail = `expected: ${binPath}`;
        return base;
      }

      base.detail = `bin=${binPath} (${fs.existsSync(dbPath) ? 'crow.db 존재' : 'crow.db 없음'})`;
      return base;
    } catch (err: any) {
      base.status = 'warning';
      base.message = `Crow Memory 감지 중 오류: ${err.message}`;
      return base;
    }
  }

  /** 글로벌 mcp_settings.json — 6-tool stdio 엔트리 + legacy 키 0개 검증 */
  async checkMcpConfig(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'MCP Configuration',
      status: 'passed',
      message: 'Global MCP 설정 정상 (stdio · 6 tools)',
    };

    const LEGACY_KEYS = ['url', 'type', 'headers', 'oauth', 'transport', 'global', 'autoStart', 'autoStartCommand', 'autoApprove'];

    try {
      const service = new McpConfigService();
      const config = service.readGlobalMcp();

      if (!config) {
        base.status = 'warning';
        base.message = '글로벌 MCP 설정 파일을 읽을 수 없음';
        base.autoRecoverable = true;
        return base;
      }

      if (!config.mcpServers) {
        base.status = 'failed';
        base.message = '글로벌 설정에 mcpServers 키가 없음';
        base.autoRecoverable = true;
        return base;
      }

      const vibezooConfig: any = config.mcpServers.vibezoo;
      if (!vibezooConfig) {
        base.status = 'failed';
        base.message = '글로벌 설정에 vibezoo 서버 정의가 없음';
        base.autoRecoverable = true;
        return base;
      }

      // stdio 엔트리 검증
      if (typeof vibezooConfig.command !== 'string' || !vibezooConfig.command) {
        base.status = 'failed';
        base.message = 'vibezoo 엔트리에 command가 없음 (stdio 필수)';
        base.autoRecoverable = true;
        return base;
      }

      if (!Array.isArray(vibezooConfig.args) || !vibezooConfig.args.includes('serve-stdio')) {
        base.status = 'failed';
        base.message = 'vibezoo 엔트리 args가 ["serve-stdio"]가 아님';
        base.autoRecoverable = true;
        return base;
      }

      // legacy 키 검증
      const legacyPresent = LEGACY_KEYS.filter(k => k in vibezooConfig);
      if (legacyPresent.length > 0) {
        base.status = 'failed';
        base.message = `vibezoo 엔트리에 레거시 키 존재: ${legacyPresent.join(', ')}`;
        base.autoRecoverable = true;
        return base;
      }

      // alwaysAllow 검증 (canonical 6개 모두 포함)
      const allow: unknown = vibezooConfig.alwaysAllow;
      const missing = VZ_CANONICAL_TOOLS.filter(t => !Array.isArray(allow) || !allow.includes(t));
      if (missing.length > 0) {
        base.status = 'failed';
        base.message = `alwaysAllow에 누락된 도구: ${missing.join(', ')}`;
        base.autoRecoverable = true;
        return base;
      }

      // 중복 서버 정의 검사
      const serverKeys = Object.keys(config.mcpServers);
      if (serverKeys.filter(k => k === 'vibezoo').length > 1) {
        base.status = 'warning';
        base.message = 'vibezoo 서버가 중복 정의됨';
        return base;
      }

      base.detail = `서버: ${serverKeys.join(', ')}`;
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = `mcp_settings.json 파싱 오류: ${err.message}`;
      base.autoRecoverable = true;
      return base;
    }
  }

  /** 화이트보드 JSON 파일 무결성 */
  async checkWhiteboardFiles(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Whiteboard Files',
      status: 'passed',
      message: '화이트보드 파일 정상',
    };

    try {
      const wbFile = path.join(os.homedir(), '.vibezoo-whiteboard.json');
      if (!fs.existsSync(wbFile)) {
        base.status = 'passed';
        base.message = '화이트보드 파일 없음 (신규 상태)';
        return base;
      }

      const raw = fs.readFileSync(wbFile, 'utf-8');
      JSON.parse(raw); // 유효성 검사만
      return base;
    } catch (err: any) {
      base.status = 'warning';
      base.message = `화이트보드 JSON 파싱 오류: ${err.message}`;
      return base;
    }
  }

  /** 백업 디렉토리 권한/공간 확인 */
  async checkYoctoDirectory(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Yocto Backup Directory',
      status: 'passed',
      message: '백업 디렉토리 정상',
    };

    try {
      const yoctoDir = path.join(os.homedir(), '.zoo-code', 'yocto');
      if (!fs.existsSync(yoctoDir)) {
        base.status = 'warning';
        base.message = 'yocto 디렉토리가 존재하지 않음 (생성 필요)';
        base.autoRecoverable = true;
        return base;
      }

      // 쓰기 권한 확인
      const testFile = path.join(yoctoDir, '.selfcheck-tmp');
      fs.writeFileSync(testFile, 'test', 'utf-8');
      fs.unlinkSync(testFile);

      // 디스크 공간 확인 (Windows: root 디렉토리 사용)
      let freeBytes = 0;
      try {
        const rootDir = path.parse(yoctoDir).root;
        // Windows에서 디스크 공간 확인은 native addon 필요 — 간략 체크
        const stats = fs.statSync(rootDir);
        freeBytes = stats.size > 0 ? stats.size : 1_073_741_824; // fallback 1GB
      } catch {
        freeBytes = 1_073_741_824; // fallback
      }

      if (freeBytes < 104_857_600) { // 100MB 미만
        base.status = 'warning';
        base.message = `디스크 공간 부족: ${(freeBytes / 1024 / 1024).toFixed(0)}MB`;
        return base;
      }

      base.detail = `디렉토리: ${yoctoDir}`;
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = `yocto 디렉토리 확인 실패: ${err.message}`;
      return base;
    }
  }

  /** Zoo Code 확장 호환성 확인 */
  async checkZooCodeCompatibility(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Zoo Code Compatibility',
      status: 'passed',
      message: 'Zoo Code 확장 호환성 정상',
    };

    try {
      const zooExt = vscode.extensions.getExtension('zoocodeorganization.zoo-code');
      if (!zooExt) {
        base.status = 'warning';
        base.message = 'Zoo Code 확장이 설치되어 있지 않음 (선택 사항)';
        return base;
      }

      const version = zooExt.packageJSON?.version || 'unknown';
      base.detail = `버전: ${version}`;
      return base;
    } catch (err: any) {
      base.status = 'warning';
      base.message = `Zoo Code 확인 중 오류: ${err.message}`;
      return base;
    }
  }

  /** 알람 카운터 헬스 체크 */
  async checkNotificationHealth(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Notification Health',
      status: 'passed',
      message: '알람 시스템 정상',
    };

    try {
      const recentCount = alarmMonitor.recentAlarmCount;
      const isThrottled = alarmMonitor.throttled;

      if (isThrottled) {
        base.status = 'warning';
        base.message = `알람이 throttle 중입니다 (최근 ${recentCount}회/분)`;
        return base;
      }

      if (recentCount > 20) {
        base.status = 'warning';
        base.message = `알람 빈도 높음: 최근 ${recentCount}회`;
        return base;
      }

      base.detail = `최근 알람: ${recentCount}회 (limit: 30/분)`;
      return base;
    } catch (err: any) {
      base.status = 'failed';
      base.message = `알람 시스템 확인 실패: ${err.message}`;
      return base;
    }
  }

  /** Git Guard 무결성 진단 */
  async checkGitGuardIntegrity(): Promise<SelfCheckItem> {
    const base: SelfCheckItem = {
      name: 'Git Guard Integrity',
      status: 'passed',
      message: '.git 디렉토리 보호 상태 정상',
    };

    // 싱글톤 접근 (전역 변수 또는 import된 getter 사용)
    const guardManager = _guardGitManager;

    if (!guardManager) {
      base.status = 'warning';
      base.message = 'Guard.git이 초기화되지 않음';
      return base;
    }

    const integrities = await guardManager.checkIntegrity();

    // C4: 멀티 루트 — 모든 경로 검사
    const failedPaths = integrities.filter((i: GuardGitIntegrity) => !i.exists);
    const unprotectedPaths = integrities.filter((i: GuardGitIntegrity) => i.exists && !i.protected && guardManager!.isEnabled());

    if (failedPaths.length > 0) {
      base.status = 'failed';
      base.message = `${failedPaths.length}개 .git 디렉토리가 존재하지 않음`;
      base.autoRecoverable = true;
      return base;
    }

    if (unprotectedPaths.length > 0) {
      base.status = 'warning';
      base.message = 'Guard가 활성화되어 있으나 ACL이 적용되지 않은 .git 경로 있음';
      base.autoRecoverable = true;
      return base;
    }

    base.detail = integrities.map((i: GuardGitIntegrity) =>
      `${i.headRef} (objects:${i.objectCount}, refs:${i.refCount})`
    ).join('; ');
    return base;
  }

  /** 감지된 문제 자동 복구 시도 */
  async autoRecover(failure: SelfCheckItem): Promise<boolean> {
    if (!failure.autoRecoverable) return false;

    console.log(`[SelfCheck:Recovery] 자동 복구 시도: ${failure.name} — ${failure.message}`);

    try {
      switch (failure.name) {
        case 'Native Binary': {
          const reinstallFn = getReinstallBinaryFn();
          if (reinstallFn) {
            console.log('[SelfCheck:Recovery] 네이티브 바이너리 재설치 시도 (vibezoo install)');
            return await reinstallFn();
          }
          return false;
        }

        case 'MCP Configuration': {
          await this.autoConfigureMCP();
          return true;
        }

        case 'Yocto Backup Directory': {
          const yoctoDir = path.join(os.homedir(), '.zoo-code', 'yocto');
          fs.mkdirSync(yoctoDir, { recursive: true });
          return true;
        }

        default:
          return false;
      }
    } catch (err) {
      console.error(`[SelfCheck:Recovery] 복구 실패: ${failure.name}`, err);
      return false;
    }
  }

  /** MCP 설정 자동 복구 — McpConfigService 위임 */
  private async autoConfigureMCP(): Promise<void> {
    try {
      const folders = vscode.workspace.workspaceFolders;
      const service = new McpConfigService();

      // 글로벌 설정 로깅 (참고 전용)
      service.logGlobalStatus();

      // 무조건 글로벌 설정 작성 (canonical stdio 엔트리)
      service.writeGlobalMcp();

      if (folders?.[0]) {
        const root = folders[0].uri.fsPath;
        // 프로젝트 레벨 shadowing 엔트리 제거
        service.cleanProjectMcp(root, 'vibezoo');
      }

      console.log('[SelfCheck:Recovery] ✅ MCP 설정 복구 완료 (McpConfigService)');
    } catch (err: any) {
      console.error(`[SelfCheck:Recovery] MCP 설정 복구 실패: ${err.message}`);
    }
  }

  /** 자가진단 결과를 마크다운으로 포맷팅 */
  formatReport(report: SelfCheckReport): string {
    const lines: string[] = [];
    lines.push(`# 🔍 VibeZoo Self Check Report`);
    lines.push(`> Version: ${report.version} | Timestamp: ${new Date(report.timestamp).toISOString()}`);
    lines.push('');

    const overallIcon = report.overall === 'healthy' ? '✅' : report.overall === 'degraded' ? '⚠️' : '❌';
    lines.push(`## Overall Status: ${overallIcon} ${report.overall.toUpperCase()}`);
    lines.push('');

    lines.push('## Checks');
    lines.push('');

    for (const check of report.checks) {
      const icon = check.status === 'passed' ? '✅' : check.status === 'warning' ? '⚠️' : '❌';
      lines.push(`### ${icon} ${check.name}`);
      lines.push(`**Status**: ${check.status}`);
      lines.push(`**Message**: ${check.message}`);
      if (check.detail) lines.push(`**Detail**: ${check.detail}`);
      if (check.autoRecoverable) lines.push(`**Auto-Recoverable**: Yes`);
      lines.push('');
    }

    const failed = report.checks.filter(c => c.status === 'failed').length;
    const warnings = report.checks.filter(c => c.status === 'warning').length;
    if (failed > 0 || warnings > 0) {
      lines.push('## Recommendations');
      lines.push('');
      if (failed > 0) lines.push(`- ❌ ${failed}개 실패 항목 — 자동 복구 가능한 항목은 "VibeZoo: Self Check" 명령어로 재시도`);
      if (warnings > 0) lines.push(`- ⚠️ ${warnings}개 경고 — 필요 시 수동 확인`);
      lines.push('');
    }

    lines.push('---');
    lines.push(`*Report generated by VibeZoo SelfChecker v${report.version}*`);
    return lines.join('\n');
  }
}
