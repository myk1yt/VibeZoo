// VibeZoo: 공통 타입 정의

// ── MCP Server ─────────────────────────────────────────────

/**
 * Canonical native stdio MCP 서버 정의 (vibezoo).
 * Zoo Code global `mcp_settings.json`의 stdio 엔트리 타입 (§7.3).
 */
export interface StdioMcpServerDefinition {
  /** 실행 파일 절대 경로 (JSON-escaped, shell quote 금지) */
  command: string;
  /** 서버 args (vibezoo는 항상 ["serve-stdio"]) */
  args?: string[];
  /** 명시적 환경변수 (getDefaultEnvironment()가 커스텀 env를 제거하므로 필수) */
  env?: Record<string, string>;
  /** Zoo Code 연결 타임아웃 (초) */
  timeout?: number;
  /** 비활성화 플래그 */
  disabled?: boolean;
  /** 비활성화할 도구 목록 */
  disabledTools?: string[];
  /** 항상 허용할 도구 목록 (사용자 확인 없이 실행) */
  alwaysAllow?: string[];
}

/**
 * 레거시 URL 기반 MCP 서버 정의 (SSE/streamable-http 등).
 * vibezoo 자체는 stdio만 사용하지만, 사용자의 다른 서버 정의 보존을 위해 유지.
 */
export interface LegacyUrlMcpServerDefinition {
  url: string;
  type?: string;
  transport?: string;
  headers?: Record<string, string>;
  [key: string]: any;
}

/**
 * Zoo Code MCP 설정 파일(mcp_settings.json / .roo/mcp.json)의 개별 엔트리 타입.
 * (구 SSE 전용 McpServerDefinition을 stdio | 레거시 URL 유니언으로 대체)
 */
export type McpServerDefinition = StdioMcpServerDefinition | LegacyUrlMcpServerDefinition;

/**
 * Zoo Code MCP 설정 파일(mcp_settings.json / .roo/mcp.json)의 최상위 구조.
 */
export interface McpSettings {
  mcpServers: Record<string, McpServerDefinition>;
}

// ── Native Binary CLI (§7.1 / §7.5) ───────────────────────

export interface DoctorCheckItem {
  id: string;
  status: 'pass' | 'warn' | 'warning' | 'fail' | 'info';
  message: string;
  detail?: Record<string, any>;
  remediation?: string | null;
}

/** `vibezoo doctor --json` 출력 구조 */
export interface DoctorReport {
  version: string;
  overall: 'healthy' | 'degraded' | 'critical';
  timestamp_ms: number;
  binary_path: string;
  tool_count: number;
  checks: DoctorCheckItem[];
}

export interface NativeToolSummary {
  name: string;
  status: string;
  actions: string[];
  summary: string;
}

/** `vibezoo list-tools --json` 출력 구조 */
export interface ToolListResponse {
  version: string;
  transport: string;
  tool_count: number;
  tools: NativeToolSummary[];
}

export interface YoctoSnapshot {
  id: string;
  sessionId: string;
  timestamp: number;
  trigger: 'manual' | 'auto' | 'yolo-enter' | 'pre-edit';
  files: YoctoFileEntry[];
  crowBackupId?: string;
  isBase?: boolean;
}

// ── SelfCheck (Phase 0) ───────────────────────────────────

export interface SelfCheckReport {
  overall: 'healthy' | 'degraded' | 'critical';
  checks: SelfCheckItem[];
  timestamp: number;
  version: string;
}

export interface SelfCheckItem {
  name: string;
  status: 'passed' | 'warning' | 'failed';
  message: string;
  detail?: string;
  autoRecoverable?: boolean;
}

// ── NotificationThrottle (Phase 0) ────────────────────────

export interface ThrottleEntry {
  key: string;
  lastShown: number;
  count: number;
}

export interface YoctoFileEntry {
  originalPath: string;
  backupPath: string;
  hash: string;
  size: number;
  mtime: number;
}

export interface BuildResult {
  taskName: string;
  exitCode: number;
  stderr: string;
  stdout: string;
  timestamp: number;
  diagnostics: Diagnostic[];
  projectRoot: string;
}

export interface Diagnostic {
  file: string;
  line: number;
  column: number;
  severity: 'error' | 'warning' | 'info';
  message: string;
  code: string;
  source: string;
}

// ── Error Collection (P3/P4) ─────────────────────────────

export interface ProjectInfo {
  type: 'node' | 'rust' | 'go' | 'python' | 'java' | 'unknown';
  rootPath: string;
  buildCommand: string;
  problemMatcher: string;
  framework?: string;
}

export interface SessionSummary {
  sessionId: string;
  projectPath: string;
  startedAt: number;
  endedAt: number;
  summary: string;
  keyDecisions: string[];
  touchedFiles: string[];
  pendingTasks: string[];
  mode: string;
}

export interface EmotionalState {
  tone: 'neutral' | 'frustrated' | 'satisfied' | 'urgent';
  confidence: number;
  rejectionStreak: number;
  lastUserMessage: string;
}

export interface PermissionLevel {
  read: 1 | 2 | 3 | 4 | 5;
  create: 1 | 2 | 3 | 4 | 5;
  modify: 1 | 2 | 3 | 4 | 5;
  execute: 1 | 2 | 3 | 4 | 5;
  delete: 1 | 2 | 3 | 4 | 5;
}

export type ActionType = 'read' | 'create' | 'modify' | 'execute' | 'delete';

export interface PermissionDecision {
  decision: 'allow' | 'deny' | 'ask';
  reason: string;
  requiresUserConfirm?: boolean;
}

// ── Guard.git (v0.14.3) ──────────────────────────────────

export type GuardGitState = 'active' | 'inactive' | 'error' | 'warning';

export interface GuardGitACLResult {
  success: boolean;
  error?: string;
  command?: string;
  stdout?: string;
  stderr?: string;
}

export interface GuardGitIntegrity {
  exists: boolean;
  protected: boolean;
  headRef: string | null;
  objectCount: number;
  refCount: number;
}
