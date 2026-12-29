// VibeZoo native -- English help catalog (source of truth + fallback).
// Translated catalogs in sibling files (de.hpp, ko.hpp, ...) mirror this
// structure; empty fields fall back to these English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsEn = {
    /* tagline */ " — native MCP server & toolkit for Zoo Code",
    /* usage */ "Usage: vibezoo <command> [flags]",
    /* label_commands */ "Commands",
    /* label_flags */ "Flags",
    /* label_subcommands */ "Subcommands",
    /* label_mark_auto_fix_flags */ "Flags (mark-auto-fix)",
    /* label_example */ "Example",
    /* footer */ "Run \"vibezoo <command> --help\" for command-specific flags.",
    /* docs */ "Docs: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsEn[] = {
    {"serve-stdio", "Run the MCP stdio server (Zoo Code connects here)"},
    {"install", "Install or upgrade the binary, Zoo Code MCP entry, custom modes"},
    {"uninstall", "Remove the vibezoo MCP entry and VibeZoo custom modes"},
    {"doctor", "Read-only health check (9 checks; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "List the 6 vz_* MCP tools (--json)"},
    {"config default", "Print the built-in default config.json"},
    {"config validate", "Validate %VIBEZOO_HOME%\\config.json"},
    {"error", "Manage the local error registry (mark-auto-fix)"},
    {"--version", "Print version (--json for machine-readable)"},
};

inline constexpr HelpRowL kInstallFlagsEn[] = {
    {"--tools <target>",
     "Target(s): all|zoo-code|antigravity|claude-code|cursor|cline (default: all)"},
    {"--workspace <dir>",
     "Workspace root reported in the install summary (no writes)"},
    {"--clean-project <dir>", "Remove the vibezoo entry from <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Override the directory that receives vibezoo.exe"},
    {"--zoo-settings <path>",
     "Explicit Zoo Code mcp_settings.json path (or its directory)"},
    {"--no-modes", "Skip custom_modes.yaml (VibeZoo custom modes)"},
    {"--dry-run", "Report the plan without writing any files"},
    {"--force", "Reinstall even when the binary is already up to date"},
    {"--json", "Print the machine-readable JSON report"},
    {"-h, --help", "Show this help"},
};

inline constexpr HelpRowL kUninstallFlagsEn[] = {
    {"--tools <target>",
     "Target(s): all|zoo-code|antigravity|claude-code|cursor|cline (required)"},
    {"--zoo-settings <path>",
     "Explicit Zoo Code mcp_settings.json path (or its directory)"},
    {"--json", "Print the machine-readable JSON report"},
    {"-h, --help", "Show this help"},
};

inline constexpr HelpRowL kDoctorFlagsEn[] = {
    {"--json", "Print the machine-readable JSON report"},
    {"--workspace <dir>",
     "Workspace directory to inspect (default: current directory)"},
    {"--zoo-settings <path>",
     "Explicit Zoo Code mcp_settings.json path (or its directory)"},
    {"-h, --help", "Show this help"},
};

inline constexpr HelpRowL kListToolsFlagsEn[] = {
    {"--json", "Print the machine-readable JSON list"},
    {"-h, --help", "Show this help"},
};

inline constexpr HelpRowL kConfigSubcommandsEn[] = {
    {"default", "Print the built-in default config.json"},
    {"validate", "Validate %VIBEZOO_HOME%\\config.json and print {valid, errors}"},
    {"-h, --help", "Show this help"},
};

inline constexpr HelpRowL kErrorFlagsEn[] = {
    {"--entry-id <id>", "Error registry entry id"},
    {"--success <true|false>", "Whether the auto-fix attempt succeeded"},
    {"-h, --help", "Show this help"},
};

inline constexpr HelpRowL kVersionFlagsEn[] = {
    {"--json", "Print the machine-readable JSON object"},
    {"-h, --help", "Show this help"},
};

inline constexpr HelpPageL kPagesEn[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Usage: vibezoo serve-stdio",
        /* summary */ "Run the MCP stdio server. Reads newline-delimited JSON-RPC 2.0 "
                      "(NDJSON)\nrequests from stdin, writes responses to stdout, produces "
                      "0 stderr bytes,\nand exits 0 on stdin EOF.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Usage: vibezoo install [flags]",
        /* summary */ "Install or upgrade the vibezoo binary, the Zoo Code MCP entry "
                      "and the\nVibeZoo custom modes for the selected tools.",
        /* rows_label */ "Flags",
        /* rows */ kInstallFlagsEn,
        /* row_count */ std::size(kInstallFlagsEn),
        /* note */ "This command NEVER deletes user data and always writes .bak "
                   "backups before\nchanging files.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Usage: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Remove the vibezoo MCP entry from mcp_settings.json and the "
                      "VibeZoo custom\nmode blocks from custom_modes.yaml.",
        /* rows_label */ "Flags",
        /* rows */ kUninstallFlagsEn,
        /* row_count */ std::size(kUninstallFlagsEn),
        /* note */ "Removes: the vibezoo MCP entry and VibeZoo custom modes.\n"
                   "Leaves: vibezoo.exe, %VIBEZOO_HOME% (config, error registry), "
                   "foreign MCP\nentries and foreign custom modes. A .bak backup is "
                   "written before every\nmodified file.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Usage: vibezoo doctor [flags]",
        /* summary */ "Read-only health check: runs 9 checks and reports "
                      "healthy|degraded|critical.\nNever writes to disk.",
        /* rows_label */ "Flags",
        /* rows */ kDoctorFlagsEn,
        /* row_count */ std::size(kDoctorFlagsEn),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Usage: vibezoo list-tools [flags]",
        /* summary */ "List the 6 vz_* MCP tools with their actions, status and summary.",
        /* rows_label */ "Flags",
        /* rows */ kListToolsFlagsEn,
        /* row_count */ std::size(kListToolsFlagsEn),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Usage: vibezoo config default|validate",
        /* summary */ "Inspect the active configuration and validate "
                      "%VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Subcommands",
        /* rows */ kConfigSubcommandsEn,
        /* row_count */ std::size(kConfigSubcommandsEn),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Usage: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Manage the local error registry. mark-auto-fix records whether "
                      "an auto-fix\nattempt for an entry succeeded.",
        /* rows_label */ "Flags (mark-auto-fix)",
        /* rows */ kErrorFlagsEn,
        /* row_count */ std::size(kErrorFlagsEn),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Usage: vibezoo --version [--json]",
        /* summary */ "Print the VibeZoo version. --json prints "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Flags",
        /* rows */ kVersionFlagsEn,
        /* row_count */ std::size(kVersionFlagsEn),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogEn = {
    /* tag */ "en",
    /* labels */ &kLabelsEn,
    /* pages */ kPagesEn,
    /* page_count */ std::size(kPagesEn),
    /* commands */ kCommandsEn,
    /* command_count */ std::size(kCommandsEn),
};

}  // namespace vibezoo::i18n::locales
