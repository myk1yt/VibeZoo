// VibeZoo native -- Simplified Chinese help catalog. Mirrors en.hpp; empty
// fields fall back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsZhCN = {
    /* tagline */ " — Zoo Code 的原生 MCP 服务器与工具包",
    /* usage */ "用法：vibezoo <command> [flags]",
    /* label_commands */ "命令",
    /* label_flags */ "标志",
    /* label_subcommands */ "子命令",
    /* label_mark_auto_fix_flags */ "标志 (mark-auto-fix)",
    /* label_example */ "示例",
    /* footer */ "运行 \"vibezoo <command> --help\" 查看各命令的标志。",
    /* docs */ "文档: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsZhCN[] = {
    {"serve-stdio", "运行 MCP stdio 服务器（Zoo Code 连接到这里）"},
    {"install", "安装或升级二进制文件、Zoo Code MCP 条目、自定义模式"},
    {"uninstall", "移除 vibezoo MCP 条目和 VibeZoo 自定义模式"},
    {"doctor", "只读健康检查（9 项; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "列出 6 个 vz_* MCP 工具（--json）"},
    {"config default", "输出内置默认 config.json"},
    {"config validate", "校验 %VIBEZOO_HOME%\\config.json"},
    {"error", "管理本地错误注册表（mark-auto-fix）"},
    {"--version", "输出版本（--json 输出机器可读格式）"},
};

inline constexpr HelpRowL kInstallFlagsZhCN[] = {
    {"--tools <target>",
     "目标: all|zoo-code|antigravity|claude-code|cursor|cline (默认: all)"},
    {"--workspace <dir>",
     "安装摘要中显示的工作区根目录（不写入）"},
    {"--clean-project <dir>", "从 <dir>\\.roo\\mcp.json 中移除 vibezoo 条目"},
    {"--bin-dir <dir>", "覆盖接收 vibezoo.exe 的目录"},
    {"--zoo-settings <path>",
     "显式指定 Zoo Code mcp_settings.json 路径（或其目录）"},
    {"--no-modes", "跳过 custom_modes.yaml（VibeZoo 自定义模式）"},
    {"--dry-run", "只报告计划，不写入任何文件"},
    {"--force", "即使二进制已最新也重新安装"},
    {"--json", "输出机器可读的 JSON 报告"},
    {"-h, --help", "显示此帮助"},
};

inline constexpr HelpRowL kUninstallFlagsZhCN[] = {
    {"--tools <target>",
     "目标: all|zoo-code|antigravity|claude-code|cursor|cline (必填)"},
    {"--zoo-settings <path>",
     "显式指定 Zoo Code mcp_settings.json 路径（或其目录）"},
    {"--json", "输出机器可读的 JSON 报告"},
    {"-h, --help", "显示此帮助"},
};

inline constexpr HelpRowL kDoctorFlagsZhCN[] = {
    {"--json", "输出机器可读的 JSON 报告"},
    {"--workspace <dir>",
     "要检查的工作区目录（默认: 当前目录）"},
    {"--zoo-settings <path>",
     "显式指定 Zoo Code mcp_settings.json 路径（或其目录）"},
    {"-h, --help", "显示此帮助"},
};

inline constexpr HelpRowL kListToolsFlagsZhCN[] = {
    {"--json", "输出机器可读的 JSON 列表"},
    {"-h, --help", "显示此帮助"},
};

inline constexpr HelpRowL kConfigSubcommandsZhCN[] = {
    {"default", "输出内置默认 config.json"},
    {"validate", "校验 %VIBEZOO_HOME%\\config.json 并输出 {valid, errors}"},
    {"-h, --help", "显示此帮助"},
};

inline constexpr HelpRowL kErrorFlagsZhCN[] = {
    {"--entry-id <id>", "错误注册表条目 ID"},
    {"--success <true|false>", "自动修复尝试是否成功"},
    {"-h, --help", "显示此帮助"},
};

inline constexpr HelpRowL kVersionFlagsZhCN[] = {
    {"--json", "输出机器可读的 JSON 对象"},
    {"-h, --help", "显示此帮助"},
};

inline constexpr HelpPageL kPagesZhCN[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "用法：vibezoo serve-stdio",
        /* summary */ "运行 MCP stdio 服务器。从 stdin 读取换行分隔的 JSON-RPC 2.0 "
                      "(NDJSON)\n请求，将响应写入 stdout，stderr 输出 0 字节，\n"
                      "并在 stdin EOF 时以退出码 0 结束。",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "用法：vibezoo install [flags]",
        /* summary */ "安装或升级 vibezoo 二进制文件、Zoo Code MCP 条目\n"
                      "以及所选工具的 VibeZoo 自定义模式。",
        /* rows_label */ "标志",
        /* rows */ kInstallFlagsZhCN,
        /* row_count */ std::size(kInstallFlagsZhCN),
        /* note */ "此命令绝不删除用户数据，并总是在\n"
                   "修改文件前写入 .bak 备份。",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "用法：vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "从 mcp_settings.json 移除 vibezoo MCP 条目，\n"
                      "并从 custom_modes.yaml 移除 VibeZoo 自定义模式块。",
        /* rows_label */ "标志",
        /* rows */ kUninstallFlagsZhCN,
        /* row_count */ std::size(kUninstallFlagsZhCN),
        /* note */ "移除: vibezoo MCP 条目和 VibeZoo 自定义模式。\n"
                   "保留: vibezoo.exe、%VIBEZOO_HOME%（config、错误注册表）、\n"
                   "外部 MCP 条目和外部自定义模式。每个被修改的文件\n"
                   "都会先写入 .bak 备份。",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "用法：vibezoo doctor [flags]",
        /* summary */ "只读健康检查: 运行 9 项检查并报告 "
                      "healthy|degraded|critical。\n绝不写入磁盘。",
        /* rows_label */ "标志",
        /* rows */ kDoctorFlagsZhCN,
        /* row_count */ std::size(kDoctorFlagsZhCN),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "用法：vibezoo list-tools [flags]",
        /* summary */ "列出 6 个 vz_* MCP 工具及其操作、状态和摘要。",
        /* rows_label */ "标志",
        /* rows */ kListToolsFlagsZhCN,
        /* row_count */ std::size(kListToolsFlagsZhCN),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "用法：vibezoo config default|validate",
        /* summary */ "查看当前配置并校验 "
                      "%VIBEZOO_HOME%\\config.json。",
        /* rows_label */ "子命令",
        /* rows */ kConfigSubcommandsZhCN,
        /* row_count */ std::size(kConfigSubcommandsZhCN),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "用法：vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "管理本地错误注册表。mark-auto-fix 记录某条目的\n"
                      "自动修复尝试是否成功。",
        /* rows_label */ "标志 (mark-auto-fix)",
        /* rows */ kErrorFlagsZhCN,
        /* row_count */ std::size(kErrorFlagsZhCN),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "用法：vibezoo --version [--json]",
        /* summary */ "输出 VibeZoo 版本。--json 输出 "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}。",
        /* rows_label */ "标志",
        /* rows */ kVersionFlagsZhCN,
        /* row_count */ std::size(kVersionFlagsZhCN),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogZhCN = {
    /* tag */ "zh-CN",
    /* labels */ &kLabelsZhCN,
    /* pages */ kPagesZhCN,
    /* page_count */ std::size(kPagesZhCN),
    /* commands */ kCommandsZhCN,
    /* command_count */ std::size(kCommandsZhCN),
};

}  // namespace vibezoo::i18n::locales
