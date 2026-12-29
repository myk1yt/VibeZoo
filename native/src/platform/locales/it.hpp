// VibeZoo native -- Italian help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsIt = {
    /* tagline */ " — server MCP nativo e toolkit per Zoo Code",
    /* usage */ "Uso: vibezoo <command> [flags]",
    /* label_commands */ "Comandi",
    /* label_flags */ "Opzioni",
    /* label_subcommands */ "Sottocomandi",
    /* label_mark_auto_fix_flags */ "Opzioni (mark-auto-fix)",
    /* label_example */ "Esempio",
    /* footer */ "Esegui \"vibezoo <command> --help\" per le opzioni specifiche di ogni comando.",
    /* docs */ "Documentazione: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsIt[] = {
    {"serve-stdio", "Avvia il server MCP stdio (Zoo Code si connette qui)"},
    {"install", "Installa o aggiorna il binario, la voce MCP di Zoo Code e le modalità personalizzate"},
    {"uninstall", "Rimuove la voce MCP vibezoo e le modalità personalizzate VibeZoo"},
    {"doctor", "Controllo di integrità in sola lettura (9 controlli; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Elenca i 6 strumenti MCP vz_* (--json)"},
    {"config default", "Stampa il config.json predefinito integrato"},
    {"config validate", "Valida %VIBEZOO_HOME%\\config.json"},
    {"error", "Gestisce il registro locale degli errori (mark-auto-fix)"},
    {"--version", "Stampa la versione (--json per un formato leggibile dalla macchina)"},
};

inline constexpr HelpRowL kInstallFlagsIt[] = {
    {"--tools <target>",
     "Destinazione/i: all|zoo-code|antigravity|claude-code|cursor|cline (predefinito: all)"},
    {"--workspace <dir>",
     "Radice del workspace riportata nel riepilogo di installazione (nessuna scrittura)"},
    {"--clean-project <dir>", "Rimuove la voce vibezoo da <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Sostituisce la directory che riceve vibezoo.exe"},
    {"--zoo-settings <path>",
     "Percorso esplicito del mcp_settings.json di Zoo Code (o la sua directory)"},
    {"--no-modes", "Salta custom_modes.yaml (modalità personalizzate VibeZoo)"},
    {"--dry-run", "Mostra il piano senza scrivere alcun file"},
    {"--force", "Reinstalla anche se il binario è già aggiornato"},
    {"--json", "Stampa il report JSON leggibile dalla macchina"},
    {"-h, --help", "Mostra questo aiuto"},
};

inline constexpr HelpRowL kUninstallFlagsIt[] = {
    {"--tools <target>",
     "Destinazione/i: all|zoo-code|antigravity|claude-code|cursor|cline (obbligatorio)"},
    {"--zoo-settings <path>",
     "Percorso esplicito del mcp_settings.json di Zoo Code (o la sua directory)"},
    {"--json", "Stampa il report JSON leggibile dalla macchina"},
    {"-h, --help", "Mostra questo aiuto"},
};

inline constexpr HelpRowL kDoctorFlagsIt[] = {
    {"--json", "Stampa il report JSON leggibile dalla macchina"},
    {"--workspace <dir>",
     "Directory del workspace da ispezionare (predefinita: directory corrente)"},
    {"--zoo-settings <path>",
     "Percorso esplicito del mcp_settings.json di Zoo Code (o la sua directory)"},
    {"-h, --help", "Mostra questo aiuto"},
};

inline constexpr HelpRowL kListToolsFlagsIt[] = {
    {"--json", "Stampa l'elenco JSON leggibile dalla macchina"},
    {"-h, --help", "Mostra questo aiuto"},
};

inline constexpr HelpRowL kConfigSubcommandsIt[] = {
    {"default", "Stampa il config.json predefinito integrato"},
    {"validate", "Valida %VIBEZOO_HOME%\\config.json e stampa {valid, errors}"},
    {"-h, --help", "Mostra questo aiuto"},
};

inline constexpr HelpRowL kErrorFlagsIt[] = {
    {"--entry-id <id>", "Id della voce nel registro errori"},
    {"--success <true|false>", "Se il tentativo di correzione automatica è riuscito"},
    {"-h, --help", "Mostra questo aiuto"},
};

inline constexpr HelpRowL kVersionFlagsIt[] = {
    {"--json", "Stampa l'oggetto JSON leggibile dalla macchina"},
    {"-h, --help", "Mostra questo aiuto"},
};

inline constexpr HelpPageL kPagesIt[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Uso: vibezoo serve-stdio",
        /* summary */ "Avvia il server MCP stdio. Legge richieste JSON-RPC 2.0 delimitate da newline\n"
                      "(NDJSON) da stdin, scrive le risposte su stdout, produce 0 byte su stderr\n"
                      "ed esce con codice 0 all'EOF su stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Uso: vibezoo install [flags]",
        /* summary */ "Installa o aggiorna il binario vibezoo, la voce MCP di Zoo Code e le\n"
                      "modalità personalizzate VibeZoo per gli strumenti selezionati.",
        /* rows_label */ "Opzioni",
        /* rows */ kInstallFlagsIt,
        /* row_count */ std::size(kInstallFlagsIt),
        /* note */ "Questo comando non elimina MAI dati utente e scrive sempre backup .bak\n"
                   "prima di modificare i file.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Uso: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Rimuove la voce MCP vibezoo da mcp_settings.json e i blocchi delle modalità\n"
                      "personalizzate VibeZoo da custom_modes.yaml.",
        /* rows_label */ "Opzioni",
        /* rows */ kUninstallFlagsIt,
        /* row_count */ std::size(kUninstallFlagsIt),
        /* note */ "Rimuove: la voce MCP vibezoo e le modalità personalizzate VibeZoo.\n"
                   "Mantiene: vibezoo.exe, %VIBEZOO_HOME% (config, registro errori), voci MCP\n"
                   "esterne e modalità personalizzate esterne. Un backup .bak viene scritto\n"
                   "prima di ogni file modificato.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Uso: vibezoo doctor [flags]",
        /* summary */ "Controllo di integrità in sola lettura: esegue 9 controlli e riporta\n"
                      "healthy|degraded|critical. Non scrive mai su disco.",
        /* rows_label */ "Opzioni",
        /* rows */ kDoctorFlagsIt,
        /* row_count */ std::size(kDoctorFlagsIt),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Uso: vibezoo list-tools [flags]",
        /* summary */ "Elenca i 6 strumenti MCP vz_* con azioni, stato e riepilogo.",
        /* rows_label */ "Opzioni",
        /* rows */ kListToolsFlagsIt,
        /* row_count */ std::size(kListToolsFlagsIt),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Uso: vibezoo config default|validate",
        /* summary */ "Ispeziona la configurazione attiva e valida %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Sottocomandi",
        /* rows */ kConfigSubcommandsIt,
        /* row_count */ std::size(kConfigSubcommandsIt),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Uso: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Gestisce il registro locale degli errori. mark-auto-fix registra se un\n"
                      "tentativo di correzione automatica per una voce è riuscito.",
        /* rows_label */ "Opzioni (mark-auto-fix)",
        /* rows */ kErrorFlagsIt,
        /* row_count */ std::size(kErrorFlagsIt),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Uso: vibezoo --version [--json]",
        /* summary */ "Stampa la versione di VibeZoo. --json stampa "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Opzioni",
        /* rows */ kVersionFlagsIt,
        /* row_count */ std::size(kVersionFlagsIt),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogIt = {
    /* tag */ "it",
    /* labels */ &kLabelsIt,
    /* pages */ kPagesIt,
    /* page_count */ std::size(kPagesIt),
    /* commands */ kCommandsIt,
    /* command_count */ std::size(kCommandsIt),
};

}  // namespace vibezoo::i18n::locales
