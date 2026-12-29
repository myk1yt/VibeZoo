// VibeZoo native -- German help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsDe = {
    /* tagline */ " — nativer MCP-Server & Toolkit für Zoo Code",
    /* usage */ "Verwendung: vibezoo <command> [flags]",
    /* label_commands */ "Befehle",
    /* label_flags */ "Optionen",
    /* label_subcommands */ "Unterbefehle",
    /* label_mark_auto_fix_flags */ "Optionen (mark-auto-fix)",
    /* label_example */ "Beispiel",
    /* footer */ "\"vibezoo <command> --help\" zeigt die Optionen eines Befehls.",
    /* docs */ "Doku: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsDe[] = {
    {"serve-stdio", "MCP-stdio-Server starten (Zoo Code verbindet sich hier)"},
    {"install", "Binary, MCP-Eintrag für Zoo Code und Custom Modes installieren oder aktualisieren"},
    {"uninstall", "vibezoo-MCP-Eintrag und VibeZoo Custom Modes entfernen"},
    {"doctor", "Health-Check nur lesend (9 Prüfungen; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Die 6 vz_*-MCP-Tools auflisten (--json)"},
    {"config default", "Eingebaute Standard-config.json ausgeben"},
    {"config validate", "%VIBEZOO_HOME%\\config.json prüfen"},
    {"error", "Lokales Fehlerregister verwalten (mark-auto-fix)"},
    {"--version", "Version ausgeben (--json für maschinenlesbare Ausgabe)"},
};

inline constexpr HelpRowL kInstallFlagsDe[] = {
    {"--tools <target>",
     "Ziel(e): all|zoo-code|antigravity|claude-code|cursor|cline (Standard: all)"},
    {"--workspace <dir>",
     "Workspace-Wurzel in der Installationszusammenfassung (keine Schreibzugriffe)"},
    {"--clean-project <dir>", "vibezoo-Eintrag aus <dir>\\.roo\\mcp.json entfernen"},
    {"--bin-dir <dir>", "Zielverzeichnis für vibezoo.exe überschreiben"},
    {"--zoo-settings <path>",
     "Expliziter Pfad zur Zoo Code mcp_settings.json (oder deren Verzeichnis)"},
    {"--no-modes", "custom_modes.yaml überspringen (VibeZoo Custom Modes)"},
    {"--dry-run", "Plan anzeigen, ohne Dateien zu schreiben"},
    {"--force", "Neu installieren, auch wenn das Binary aktuell ist"},
    {"--json", "Maschinenlesbaren JSON-Bericht ausgeben"},
    {"-h, --help", "Diese Hilfe anzeigen"},
};

inline constexpr HelpRowL kUninstallFlagsDe[] = {
    {"--tools <target>",
     "Ziel(e): all|zoo-code|antigravity|claude-code|cursor|cline (erforderlich)"},
    {"--zoo-settings <path>",
     "Expliziter Pfad zur Zoo Code mcp_settings.json (oder deren Verzeichnis)"},
    {"--json", "Maschinenlesbaren JSON-Bericht ausgeben"},
    {"-h, --help", "Diese Hilfe anzeigen"},
};

inline constexpr HelpRowL kDoctorFlagsDe[] = {
    {"--json", "Maschinenlesbaren JSON-Bericht ausgeben"},
    {"--workspace <dir>",
     "Zu prüfendes Workspace-Verzeichnis (Standard: aktuelles Verzeichnis)"},
    {"--zoo-settings <path>",
     "Expliziter Pfad zur Zoo Code mcp_settings.json (oder deren Verzeichnis)"},
    {"-h, --help", "Diese Hilfe anzeigen"},
};

inline constexpr HelpRowL kListToolsFlagsDe[] = {
    {"--json", "Maschinenlesbare JSON-Liste ausgeben"},
    {"-h, --help", "Diese Hilfe anzeigen"},
};

inline constexpr HelpRowL kConfigSubcommandsDe[] = {
    {"default", "Eingebaute Standard-config.json ausgeben"},
    {"validate", "%VIBEZOO_HOME%\\config.json prüfen und {valid, errors} ausgeben"},
    {"-h, --help", "Diese Hilfe anzeigen"},
};

inline constexpr HelpRowL kErrorFlagsDe[] = {
    {"--entry-id <id>", "ID des Eintrags im Fehlerregister"},
    {"--success <true|false>", "Ob der Auto-Fix-Versuch erfolgreich war"},
    {"-h, --help", "Diese Hilfe anzeigen"},
};

inline constexpr HelpRowL kVersionFlagsDe[] = {
    {"--json", "Maschinenlesbares JSON-Objekt ausgeben"},
    {"-h, --help", "Diese Hilfe anzeigen"},
};

inline constexpr HelpPageL kPagesDe[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Verwendung: vibezoo serve-stdio",
        /* summary */ "MCP-stdio-Server starten. Liest zeilengetrennte JSON-RPC-2.0-Anfragen\n"
                      "(NDJSON) von stdin, schreibt Antworten nach stdout, erzeugt 0 stderr-Bytes\n"
                      "und endet mit Exit-Code 0 bei EOF auf stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Verwendung: vibezoo install [flags]",
        /* summary */ "vibezoo-Binary, den Zoo Code MCP-Eintrag und die VibeZoo Custom Modes\n"
                      "für die ausgewählten Tools installieren oder aktualisieren.",
        /* rows_label */ "Optionen",
        /* rows */ kInstallFlagsDe,
        /* row_count */ std::size(kInstallFlagsDe),
        /* note */ "Dieser Befehl löscht NIEMALS Benutzerdaten und schreibt vor jeder\n"
                   "Dateiänderung .bak-Backups.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Verwendung: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Den vibezoo-MCP-Eintrag aus mcp_settings.json und die Blöcke der\n"
                      "VibeZoo Custom Modes aus custom_modes.yaml entfernen.",
        /* rows_label */ "Optionen",
        /* rows */ kUninstallFlagsDe,
        /* row_count */ std::size(kUninstallFlagsDe),
        /* note */ "Entfernt: den vibezoo-MCP-Eintrag und VibeZoo Custom Modes.\n"
                   "Behält: vibezoo.exe, %VIBEZOO_HOME% (Config, Fehlerregister), fremde\n"
                   "MCP-Einträge und fremde Custom Modes. Vor jeder geänderten Datei wird\n"
                   "ein .bak-Backup geschrieben.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Verwendung: vibezoo doctor [flags]",
        /* summary */ "Health-Check nur lesend: führt 9 Prüfungen aus und meldet healthy|degraded|critical.\n"
                      "Schreibt nie auf den Datenträger.",
        /* rows_label */ "Optionen",
        /* rows */ kDoctorFlagsDe,
        /* row_count */ std::size(kDoctorFlagsDe),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Verwendung: vibezoo list-tools [flags]",
        /* summary */ "Die 6 vz_*-MCP-Tools mit Aktionen, Status und Kurzbeschreibung auflisten.",
        /* rows_label */ "Optionen",
        /* rows */ kListToolsFlagsDe,
        /* row_count */ std::size(kListToolsFlagsDe),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Verwendung: vibezoo config default|validate",
        /* summary */ "Aktive Konfiguration ansehen und %VIBEZOO_HOME%\\config.json prüfen.",
        /* rows_label */ "Unterbefehle",
        /* rows */ kConfigSubcommandsDe,
        /* row_count */ std::size(kConfigSubcommandsDe),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Verwendung: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Lokales Fehlerregister verwalten. mark-auto-fix hält fest, ob ein\n"
                      "Auto-Fix-Versuch für einen Eintrag erfolgreich war.",
        /* rows_label */ "Optionen (mark-auto-fix)",
        /* rows */ kErrorFlagsDe,
        /* row_count */ std::size(kErrorFlagsDe),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Verwendung: vibezoo --version [--json]",
        /* summary */ "VibeZoo-Version ausgeben. --json gibt "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"} aus.",
        /* rows_label */ "Optionen",
        /* rows */ kVersionFlagsDe,
        /* row_count */ std::size(kVersionFlagsDe),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogDe = {
    /* tag */ "de",
    /* labels */ &kLabelsDe,
    /* pages */ kPagesDe,
    /* page_count */ std::size(kPagesDe),
    /* commands */ kCommandsDe,
    /* command_count */ std::size(kCommandsDe),
};

}  // namespace vibezoo::i18n::locales
