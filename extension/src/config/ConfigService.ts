import * as vscode from 'vscode';

export class ConfigService {
    // ── Native Binary 설정 ─────────────────────────────────

    /** 사용자 지정 vibezoo 네이티브 바이너리 경로 (vibezoo.binary.path, 빈 문자열 = 자동 탐색) */
    public static getBinaryPath(): string {
        return vscode.workspace.getConfiguration('vibezoo').get('binary.path', '');
    }

}
