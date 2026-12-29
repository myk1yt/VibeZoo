// VibeZoo native -- Japanese help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsJa = {
    /* tagline */ " — Zoo Code 向けネイティブ MCP サーバー & ツールキット",
    /* usage */ "使い方: vibezoo <command> [flags]",
    /* label_commands */ "コマンド",
    /* label_flags */ "フラグ",
    /* label_subcommands */ "サブコマンド",
    /* label_mark_auto_fix_flags */ "フラグ (mark-auto-fix)",
    /* label_example */ "例",
    /* footer */ "\"vibezoo <command> --help\" でコマンド別のフラグを表示します。",
    /* docs */ "ドキュメント: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsJa[] = {
    {"serve-stdio", "MCP stdio サーバーを起動 (Zoo Code がここに接続)"},
    {"install", "バイナリ、Zoo Code の MCP エントリ、カスタムモードをインストールまたはアップグレード"},
    {"uninstall", "vibezoo の MCP エントリと VibeZoo カスタムモードを削除"},
    {"doctor", "読み取り専用のヘルスチェック (9 項目; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "6 つの vz_* MCP ツールを一覧表示 (--json)"},
    {"config default", "組み込みのデフォルト config.json を出力"},
    {"config validate", "%VIBEZOO_HOME%\\config.json を検証"},
    {"error", "ローカルのエラーレジストリを管理 (mark-auto-fix)"},
    {"--version", "バージョンを出力 (--json で機械可読形式)"},
};

inline constexpr HelpRowL kInstallFlagsJa[] = {
    {"--tools <target>",
     "対象: all|zoo-code|antigravity|claude-code|cursor|cline (デフォルト: all)"},
    {"--workspace <dir>",
     "インストールサマリに表示するワークスペースルート (書き込みなし)"},
    {"--clean-project <dir>", "<dir>\\.roo\\mcp.json から vibezoo エントリを削除"},
    {"--bin-dir <dir>", "vibezoo.exe を配置するディレクトリを上書き"},
    {"--zoo-settings <path>",
     "Zoo Code の mcp_settings.json の明示パス (またはそのディレクトリ)"},
    {"--no-modes", "custom_modes.yaml をスキップ (VibeZoo カスタムモード)"},
    {"--dry-run", "ファイルを一切書き込まずに計画をレポート"},
    {"--force", "バイナリが最新でも再インストール"},
    {"--json", "機械可読な JSON レポートを出力"},
    {"-h, --help", "このヘルプを表示"},
};

inline constexpr HelpRowL kUninstallFlagsJa[] = {
    {"--tools <target>",
     "対象: all|zoo-code|antigravity|claude-code|cursor|cline (必須)"},
    {"--zoo-settings <path>",
     "Zoo Code の mcp_settings.json の明示パス (またはそのディレクトリ)"},
    {"--json", "機械可読な JSON レポートを出力"},
    {"-h, --help", "このヘルプを表示"},
};

inline constexpr HelpRowL kDoctorFlagsJa[] = {
    {"--json", "機械可読な JSON レポートを出力"},
    {"--workspace <dir>",
     "検査するワークスペースディレクトリ (デフォルト: 現在のディレクトリ)"},
    {"--zoo-settings <path>",
     "Zoo Code の mcp_settings.json の明示パス (またはそのディレクトリ)"},
    {"-h, --help", "このヘルプを表示"},
};

inline constexpr HelpRowL kListToolsFlagsJa[] = {
    {"--json", "機械可読な JSON リストを出力"},
    {"-h, --help", "このヘルプを表示"},
};

inline constexpr HelpRowL kConfigSubcommandsJa[] = {
    {"default", "組み込みのデフォルト config.json を出力"},
    {"validate", "%VIBEZOO_HOME%\\config.json を検証し、{valid, errors} を出力"},
    {"-h, --help", "このヘルプを表示"},
};

inline constexpr HelpRowL kErrorFlagsJa[] = {
    {"--entry-id <id>", "エラーレジストリのエントリ ID"},
    {"--success <true|false>", "自動修正の試行が成功したかどうか"},
    {"-h, --help", "このヘルプを表示"},
};

inline constexpr HelpRowL kVersionFlagsJa[] = {
    {"--json", "機械可読な JSON オブジェクトを出力"},
    {"-h, --help", "このヘルプを表示"},
};

inline constexpr HelpPageL kPagesJa[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "使い方: vibezoo serve-stdio",
        /* summary */ "MCP stdio サーバーを起動。改行区切り JSON-RPC 2.0 (NDJSON)\n"
                      "リクエストを stdin から読み、応答を stdout に書き、stderr は 0 バイト、\n"
                      "stdin EOF で終了コード 0 で終了します。",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "使い方: vibezoo install [flags]",
        /* summary */ "vibezoo バイナリ、Zoo Code の MCP エントリ、\n"
                      "選択したツール向けの VibeZoo カスタムモードをインストールまたはアップグレードします。",
        /* rows_label */ "フラグ",
        /* rows */ kInstallFlagsJa,
        /* row_count */ std::size(kInstallFlagsJa),
        /* note */ "このコマンドはユーザーデータを絶対に削除せず、\n"
                   "ファイル変更の前に必ず .bak バックアップを書き込みます。",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "使い方: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "mcp_settings.json から vibezoo の MCP エントリ、\n"
                      "custom_modes.yaml から VibeZoo カスタムモードブロックを削除します。",
        /* rows_label */ "フラグ",
        /* rows */ kUninstallFlagsJa,
        /* row_count */ std::size(kUninstallFlagsJa),
        /* note */ "削除対象: vibezoo の MCP エントリと VibeZoo カスタムモード。\n"
                   "残るもの: vibezoo.exe、%VIBEZOO_HOME% (config、エラーレジストリ)、\n"
                   "外部の MCP エントリと外部カスタムモード。変更するファイルには\n"
                   "必ず .bak バックアップを書き込みます。",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "使い方: vibezoo doctor [flags]",
        /* summary */ "読み取り専用のヘルスチェック: 9 項目を実行し、\n"
                      "healthy|degraded|critical をレポート。ディスクに一切書き込みません。",
        /* rows_label */ "フラグ",
        /* rows */ kDoctorFlagsJa,
        /* row_count */ std::size(kDoctorFlagsJa),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "使い方: vibezoo list-tools [flags]",
        /* summary */ "6 つの vz_* MCP ツールをアクション、ステータス、サマリ付きで一覧表示します。",
        /* rows_label */ "フラグ",
        /* rows */ kListToolsFlagsJa,
        /* row_count */ std::size(kListToolsFlagsJa),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "使い方: vibezoo config default|validate",
        /* summary */ "有効な設定を確認し、%VIBEZOO_HOME%\\config.json を検証します。",
        /* rows_label */ "サブコマンド",
        /* rows */ kConfigSubcommandsJa,
        /* row_count */ std::size(kConfigSubcommandsJa),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "使い方: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "ローカルのエラーレジストリを管理。mark-auto-fix はエントリの\n"
                      "自動修正が成功したかどうかを記録します。",
        /* rows_label */ "フラグ (mark-auto-fix)",
        /* rows */ kErrorFlagsJa,
        /* row_count */ std::size(kErrorFlagsJa),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "使い方: vibezoo --version [--json]",
        /* summary */ "VibeZoo のバージョンを出力。--json は "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"} を出力します。",
        /* rows_label */ "フラグ",
        /* rows */ kVersionFlagsJa,
        /* row_count */ std::size(kVersionFlagsJa),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogJa = {
    /* tag */ "ja",
    /* labels */ &kLabelsJa,
    /* pages */ kPagesJa,
    /* page_count */ std::size(kPagesJa),
    /* commands */ kCommandsJa,
    /* command_count */ std::size(kCommandsJa),
};

}  // namespace vibezoo::i18n::locales
