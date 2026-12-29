// VibeZoo native -- Traditional Chinese help catalog. Mirrors en.hpp; empty
// fields fall back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsZhTW = {
    /* tagline */ " — Zoo Code 的原生 MCP 伺服器與工具組",
    /* usage */ "用法：vibezoo <command> [flags]",
    /* label_commands */ "命令",
    /* label_flags */ "旗標",
    /* label_subcommands */ "子命令",
    /* label_mark_auto_fix_flags */ "旗標 (mark-auto-fix)",
    /* label_example */ "範例",
    /* footer */ "執行 \"vibezoo <command> --help\" 檢視各命令的旗標。",
    /* docs */ "文件: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsZhTW[] = {
    {"serve-stdio", "執行 MCP stdio 伺服器（Zoo Code 連線到此處）"},
    {"install", "安裝或升級二進位檔、Zoo Code MCP 項目、自訂模式"},
    {"uninstall", "移除 vibezoo MCP 項目和 VibeZoo 自訂模式"},
    {"doctor", "唯讀健康檢查（9 項; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "列出 6 個 vz_* MCP 工具（--json）"},
    {"config default", "輸出內建預設 config.json"},
    {"config validate", "驗證 %VIBEZOO_HOME%\\config.json"},
    {"error", "管理本機錯誤登錄檔（mark-auto-fix）"},
    {"--version", "輸出版本（--json 輸出機器可讀格式）"},
};

inline constexpr HelpRowL kInstallFlagsZhTW[] = {
    {"--tools <target>",
     "目標: all|zoo-code|antigravity|claude-code|cursor|cline (預設: all)"},
    {"--workspace <dir>",
     "安裝摘要中顯示的工作區根目錄（不寫入）"},
    {"--clean-project <dir>", "從 <dir>\\.roo\\mcp.json 移除 vibezoo 項目"},
    {"--bin-dir <dir>", "覆寫接收 vibezoo.exe 的目錄"},
    {"--zoo-settings <path>",
     "明確指定 Zoo Code mcp_settings.json 路徑（或其目錄）"},
    {"--no-modes", "略過 custom_modes.yaml（VibeZoo 自訂模式）"},
    {"--dry-run", "只報告計畫，不寫入任何檔案"},
    {"--force", "即使二進位檔已最新仍重新安裝"},
    {"--json", "輸出機器可讀的 JSON 報告"},
    {"-h, --help", "顯示此說明"},
};

inline constexpr HelpRowL kUninstallFlagsZhTW[] = {
    {"--tools <target>",
     "目標: all|zoo-code|antigravity|claude-code|cursor|cline (必填)"},
    {"--zoo-settings <path>",
     "明確指定 Zoo Code mcp_settings.json 路徑（或其目錄）"},
    {"--json", "輸出機器可讀的 JSON 報告"},
    {"-h, --help", "顯示此說明"},
};

inline constexpr HelpRowL kDoctorFlagsZhTW[] = {
    {"--json", "輸出機器可讀的 JSON 報告"},
    {"--workspace <dir>",
     "要檢查的工作區目錄（預設: 目前目錄）"},
    {"--zoo-settings <path>",
     "明確指定 Zoo Code mcp_settings.json 路徑（或其目錄）"},
    {"-h, --help", "顯示此說明"},
};

inline constexpr HelpRowL kListToolsFlagsZhTW[] = {
    {"--json", "輸出機器可讀的 JSON 清單"},
    {"-h, --help", "顯示此說明"},
};

inline constexpr HelpRowL kConfigSubcommandsZhTW[] = {
    {"default", "輸出內建預設 config.json"},
    {"validate", "驗證 %VIBEZOO_HOME%\\config.json 並輸出 {valid, errors}"},
    {"-h, --help", "顯示此說明"},
};

inline constexpr HelpRowL kErrorFlagsZhTW[] = {
    {"--entry-id <id>", "錯誤登錄檔項目 ID"},
    {"--success <true|false>", "自動修復嘗試是否成功"},
    {"-h, --help", "顯示此說明"},
};

inline constexpr HelpRowL kVersionFlagsZhTW[] = {
    {"--json", "輸出機器可讀的 JSON 物件"},
    {"-h, --help", "顯示此說明"},
};

inline constexpr HelpPageL kPagesZhTW[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "用法：vibezoo serve-stdio",
        /* summary */ "執行 MCP stdio 伺服器。從 stdin 讀取換行分隔的 JSON-RPC 2.0 "
                      "(NDJSON)\n請求，將回應寫入 stdout，stderr 輸出 0 位元組，\n"
                      "並在 stdin EOF 時以結束碼 0 結束。",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "用法：vibezoo install [flags]",
        /* summary */ "安裝或升級 vibezoo 二進位檔、Zoo Code MCP 項目\n"
                      "以及所選工具適用的 VibeZoo 自訂模式。",
        /* rows_label */ "旗標",
        /* rows */ kInstallFlagsZhTW,
        /* row_count */ std::size(kInstallFlagsZhTW),
        /* note */ "此命令絕不刪除使用者資料，並且一律在\n"
                   "修改檔案前寫入 .bak 備份。",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "用法：vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "從 mcp_settings.json 移除 vibezoo MCP 項目，\n"
                      "並從 custom_modes.yaml 移除 VibeZoo 自訂模式區塊。",
        /* rows_label */ "旗標",
        /* rows */ kUninstallFlagsZhTW,
        /* row_count */ std::size(kUninstallFlagsZhTW),
        /* note */ "移除: vibezoo MCP 項目和 VibeZoo 自訂模式。\n"
                   "保留: vibezoo.exe、%VIBEZOO_HOME%（config、錯誤登錄檔）、\n"
                   "外部 MCP 項目和外部自訂模式。每個被修改的檔案\n"
                   "都會先寫入 .bak 備份。",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "用法：vibezoo doctor [flags]",
        /* summary */ "唯讀健康檢查: 執行 9 項檢查並回報 "
                      "healthy|degraded|critical。\n絕不寫入磁碟。",
        /* rows_label */ "旗標",
        /* rows */ kDoctorFlagsZhTW,
        /* row_count */ std::size(kDoctorFlagsZhTW),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "用法：vibezoo list-tools [flags]",
        /* summary */ "列出 6 個 vz_* MCP 工具及其操作、狀態和摘要。",
        /* rows_label */ "旗標",
        /* rows */ kListToolsFlagsZhTW,
        /* row_count */ std::size(kListToolsFlagsZhTW),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "用法：vibezoo config default|validate",
        /* summary */ "檢視目前設定並驗證 "
                      "%VIBEZOO_HOME%\\config.json。",
        /* rows_label */ "子命令",
        /* rows */ kConfigSubcommandsZhTW,
        /* row_count */ std::size(kConfigSubcommandsZhTW),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "用法：vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "管理本機錯誤登錄檔。mark-auto-fix 記錄某項目\n"
                      "的自動修復嘗試是否成功。",
        /* rows_label */ "旗標 (mark-auto-fix)",
        /* rows */ kErrorFlagsZhTW,
        /* row_count */ std::size(kErrorFlagsZhTW),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "用法：vibezoo --version [--json]",
        /* summary */ "輸出 VibeZoo 版本。--json 輸出 "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}。",
        /* rows_label */ "旗標",
        /* rows */ kVersionFlagsZhTW,
        /* row_count */ std::size(kVersionFlagsZhTW),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogZhTW = {
    /* tag */ "zh-TW",
    /* labels */ &kLabelsZhTW,
    /* pages */ kPagesZhTW,
    /* page_count */ std::size(kPagesZhTW),
    /* commands */ kCommandsZhTW,
    /* command_count */ std::size(kCommandsZhTW),
};

}  // namespace vibezoo::i18n::locales
