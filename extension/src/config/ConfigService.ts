import * as vscode from 'vscode';

export class ConfigService {
    // ── Native Binary 설정 ─────────────────────────────────

    /** User-configured vibezoo native binary path (global/application scope only; ignores workspace overrides). */
    public static getBinaryPath(): string {
        const cfg = vscode.workspace.getConfiguration('vibezoo');
        if (typeof cfg.inspect === 'function') {
            const inspected = cfg.inspect<string>('binary.path');
            return typeof inspected?.globalValue === 'string' ? inspected.globalValue : '';
        }
        return '';
    }

}
