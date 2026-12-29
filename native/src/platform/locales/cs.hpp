// VibeZoo native -- Czech help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsCs = {
    /* tagline */ " — nativní MCP server a sada nástrojů pro Zoo Code",
    /* usage */ "Použití: vibezoo <command> [flags]",
    /* label_commands */ "Příkazy",
    /* label_flags */ "Příznaky",
    /* label_subcommands */ "Podpříkazy",
    /* label_mark_auto_fix_flags */ "Příznaky (mark-auto-fix)",
    /* label_example */ "Příklad",
    /* footer */ "Spusťte \"vibezoo <command> --help\" pro příznaky konkrétního příkazu.",
    /* docs */ "Dokumentace: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsCs[] = {
    {"serve-stdio", "Spustit MCP stdio server (sem se připojuje Zoo Code)"},
    {"install", "Nainstalovat nebo upgradovat binární soubor, záznam Zoo Code v MCP, vlastní režimy"},
    {"uninstall", "Odebrat záznam vibezoo v MCP a vlastní režimy VibeZoo"},
    {"doctor", "Kontrola stavu bez zápisů (9 kontrol; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Vypsat 6 nástrojů vz_* MCP (--json)"},
    {"config default", "Vypsat vestavěný výchozí config.json"},
    {"config validate", "Ověřit %VIBEZOO_HOME%\\config.json"},
    {"error", "Spravovat lokální registr chyb (mark-auto-fix)"},
    {"--version", "Vypsat verzi (--json pro strojově čitelný formát)"},
};

inline constexpr HelpRowL kInstallFlagsCs[] = {
    {"--tools <target>",
     "Cíle: all|zoo-code|antigravity|claude-code|cursor|cline (výchozí: all)"},
    {"--workspace <dir>",
     "Kořen pracovního prostoru uvedený v souhrnu instalace (bez zápisů)"},
    {"--clean-project <dir>", "Odebrat záznam vibezoo z <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Přepsat adresář, do kterého se umístí vibezoo.exe"},
    {"--zoo-settings <path>",
     "Explicitní cesta k mcp_settings.json Zoo Code (nebo jeho adresář)"},
    {"--no-modes", "Přeskočit custom_modes.yaml (vlastní režimy VibeZoo)"},
    {"--dry-run", "Vypsat plán bez zápisu jakýchkoli souborů"},
    {"--force", "Přeinstalovat, i když je binární soubor aktuální"},
    {"--json", "Vypsat strojově čitelnou zprávu JSON"},
    {"-h, --help", "Zobrazit tuto nápovědu"},
};

inline constexpr HelpRowL kUninstallFlagsCs[] = {
    {"--tools <target>",
     "Cíle: all|zoo-code|antigravity|claude-code|cursor|cline (povinné)"},
    {"--zoo-settings <path>",
     "Explicitní cesta k mcp_settings.json Zoo Code (nebo jeho adresář)"},
    {"--json", "Vypsat strojově čitelnou zprávu JSON"},
    {"-h, --help", "Zobrazit tuto nápovědu"},
};

inline constexpr HelpRowL kDoctorFlagsCs[] = {
    {"--json", "Vypsat strojově čitelnou zprávu JSON"},
    {"--workspace <dir>",
     "Adresář pracovního prostoru ke kontrole (výchozí: aktuální adresář)"},
    {"--zoo-settings <path>",
     "Explicitní cesta k mcp_settings.json Zoo Code (nebo jeho adresář)"},
    {"-h, --help", "Zobrazit tuto nápovědu"},
};

inline constexpr HelpRowL kListToolsFlagsCs[] = {
    {"--json", "Vypsat strojově čitelný seznam JSON"},
    {"-h, --help", "Zobrazit tuto nápovědu"},
};

inline constexpr HelpRowL kConfigSubcommandsCs[] = {
    {"default", "Vypsat vestavěný výchozí config.json"},
    {"validate", "Ověřit %VIBEZOO_HOME%\\config.json a vypsat {valid, errors}"},
    {"-h, --help", "Zobrazit tuto nápovědu"},
};

inline constexpr HelpRowL kErrorFlagsCs[] = {
    {"--entry-id <id>", "ID záznamu v registru chyb"},
    {"--success <true|false>", "Zda se pokus o automatickou opravu podařil"},
    {"-h, --help", "Zobrazit tuto nápovědu"},
};

inline constexpr HelpRowL kVersionFlagsCs[] = {
    {"--json", "Vypsat strojově čitelný objekt JSON"},
    {"-h, --help", "Zobrazit tuto nápovědu"},
};

inline constexpr HelpPageL kPagesCs[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Použití: vibezoo serve-stdio",
        /* summary */ "Spustit MCP stdio server. Čte požadavky JSON-RPC 2.0 oddělené "
                      "novými\nřádky (NDJSON) ze stdin, zapisuje odpovědi na stdout, "
                      "produkuje 0 bajtů\nna stderr a při EOF stdin skončí s kódem 0.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Použití: vibezoo install [flags]",
        /* summary */ "Nainstalovat nebo upgradovat binární soubor vibezoo, záznam "
                      "Zoo Code v MCP\na vlastní režimy VibeZoo pro vybrané nástroje.",
        /* rows_label */ "Příznaky",
        /* rows */ kInstallFlagsCs,
        /* row_count */ std::size(kInstallFlagsCs),
        /* note */ "Tento příkaz NIKDY neodstraňuje uživatelská data a vždy před "
                   "úpravou\nsouborů zapíše zálohy .bak.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Použití: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Odebrat záznam vibezoo v MCP z mcp_settings.json a bloky "
                      "vlastních\nrežimů VibeZoo z custom_modes.yaml.",
        /* rows_label */ "Příznaky",
        /* rows */ kUninstallFlagsCs,
        /* row_count */ std::size(kUninstallFlagsCs),
        /* note */ "Odebere: záznam vibezoo v MCP a vlastní režimy VibeZoo.\n"
                   "Ponechá: vibezoo.exe, %VIBEZOO_HOME% (config, registr chyb),\n"
                   "cizí záznamy MCP a cizí vlastní režimy. Před každým upraveným\n"
                   "souborem se zapíše záloha .bak.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Použití: vibezoo doctor [flags]",
        /* summary */ "Kontrola stavu bez zápisů: provede 9 kontrol a ohlásí "
                      "healthy|degraded|critical.\nNikdy nezapisuje na disk.",
        /* rows_label */ "Příznaky",
        /* rows */ kDoctorFlagsCs,
        /* row_count */ std::size(kDoctorFlagsCs),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Použití: vibezoo list-tools [flags]",
        /* summary */ "Vypsat 6 nástrojů vz_* MCP s jejich akcemi, stavem a souhrnem.",
        /* rows_label */ "Příznaky",
        /* rows */ kListToolsFlagsCs,
        /* row_count */ std::size(kListToolsFlagsCs),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Použití: vibezoo config default|validate",
        /* summary */ "Zobrazit aktivní konfiguraci a ověřit "
                      "%VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Podpříkazy",
        /* rows */ kConfigSubcommandsCs,
        /* row_count */ std::size(kConfigSubcommandsCs),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Použití: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Spravovat lokální registr chyb. mark-auto-fix zaznamená, zda "
                      "pokus\no automatickou opravu záznamu uspěl.",
        /* rows_label */ "Příznaky (mark-auto-fix)",
        /* rows */ kErrorFlagsCs,
        /* row_count */ std::size(kErrorFlagsCs),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Použití: vibezoo --version [--json]",
        /* summary */ "Vypsat verzi VibeZoo. --json vypíše "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Příznaky",
        /* rows */ kVersionFlagsCs,
        /* row_count */ std::size(kVersionFlagsCs),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogCs = {
    /* tag */ "cs",
    /* labels */ &kLabelsCs,
    /* pages */ kPagesCs,
    /* page_count */ std::size(kPagesCs),
    /* commands */ kCommandsCs,
    /* command_count */ std::size(kCommandsCs),
};

}  // namespace vibezoo::i18n::locales
