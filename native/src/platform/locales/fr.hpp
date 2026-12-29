// VibeZoo native -- French help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsFr = {
    /* tagline */ " — serveur MCP natif et boîte à outils pour Zoo Code",
    /* usage */ "Utilisation : vibezoo <command> [flags]",
    /* label_commands */ "Commandes",
    /* label_flags */ "Options",
    /* label_subcommands */ "Sous-commandes",
    /* label_mark_auto_fix_flags */ "Options (mark-auto-fix)",
    /* label_example */ "Exemple",
    /* footer */ "Exécutez \"vibezoo <command> --help\" pour les options propres à chaque commande.",
    /* docs */ "Docs : https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsFr[] = {
    {"serve-stdio", "Lance le serveur MCP stdio (Zoo Code s'y connecte)"},
    {"install", "Installe ou met à jour le binaire, l'entrée MCP Zoo Code et les modes personnalisés"},
    {"uninstall", "Supprime l'entrée MCP vibezoo et les modes personnalisés VibeZoo"},
    {"doctor", "Diagnostic en lecture seule (9 vérifications ; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Liste les 6 outils MCP vz_* (--json)"},
    {"config default", "Affiche le config.json par défaut intégré"},
    {"config validate", "Valide %VIBEZOO_HOME%\\config.json"},
    {"error", "Gère le registre local d'erreurs (mark-auto-fix)"},
    {"--version", "Affiche la version (--json pour un format lisible par machine)"},
};

inline constexpr HelpRowL kInstallFlagsFr[] = {
    {"--tools <target>",
     "Cible(s) : all|zoo-code|antigravity|claude-code|cursor|cline (par défaut : all)"},
    {"--workspace <dir>",
     "Racine du workspace indiquée dans le résumé d'installation (aucune écriture)"},
    {"--clean-project <dir>", "Supprime l'entrée vibezoo de <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Remplace le répertoire qui reçoit vibezoo.exe"},
    {"--zoo-settings <path>",
     "Chemin explicite du mcp_settings.json de Zoo Code (ou son répertoire)"},
    {"--no-modes", "Ignore custom_modes.yaml (modes personnalisés VibeZoo)"},
    {"--dry-run", "Affiche le plan sans écrire aucun fichier"},
    {"--force", "Réinstalle même si le binaire est déjà à jour"},
    {"--json", "Affiche le rapport JSON lisible par machine"},
    {"-h, --help", "Affiche cette aide"},
};

inline constexpr HelpRowL kUninstallFlagsFr[] = {
    {"--tools <target>",
     "Cible(s) : all|zoo-code|antigravity|claude-code|cursor|cline (obligatoire)"},
    {"--zoo-settings <path>",
     "Chemin explicite du mcp_settings.json de Zoo Code (ou son répertoire)"},
    {"--json", "Affiche le rapport JSON lisible par machine"},
    {"-h, --help", "Affiche cette aide"},
};

inline constexpr HelpRowL kDoctorFlagsFr[] = {
    {"--json", "Affiche le rapport JSON lisible par machine"},
    {"--workspace <dir>",
     "Répertoire du workspace à inspecter (par défaut : répertoire courant)"},
    {"--zoo-settings <path>",
     "Chemin explicite du mcp_settings.json de Zoo Code (ou son répertoire)"},
    {"-h, --help", "Affiche cette aide"},
};

inline constexpr HelpRowL kListToolsFlagsFr[] = {
    {"--json", "Affiche la liste JSON lisible par machine"},
    {"-h, --help", "Affiche cette aide"},
};

inline constexpr HelpRowL kConfigSubcommandsFr[] = {
    {"default", "Affiche le config.json par défaut intégré"},
    {"validate", "Valide %VIBEZOO_HOME%\\config.json et affiche {valid, errors}"},
    {"-h, --help", "Affiche cette aide"},
};

inline constexpr HelpRowL kErrorFlagsFr[] = {
    {"--entry-id <id>", "Id de l'entrée du registre d'erreurs"},
    {"--success <true|false>", "Indique si la tentative de correction automatique a réussi"},
    {"-h, --help", "Affiche cette aide"},
};

inline constexpr HelpRowL kVersionFlagsFr[] = {
    {"--json", "Affiche l'objet JSON lisible par machine"},
    {"-h, --help", "Affiche cette aide"},
};

inline constexpr HelpPageL kPagesFr[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Utilisation : vibezoo serve-stdio",
        /* summary */ "Lance le serveur MCP stdio. Lit les requêtes JSON-RPC 2.0 délimitées par des\n"
                      "sauts de ligne (NDJSON) sur stdin, écrit les réponses sur stdout, produit\n"
                      "0 octet sur stderr et se termine avec le code 0 à l'EOF sur stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Utilisation : vibezoo install [flags]",
        /* summary */ "Installe ou met à jour le binaire vibezoo, l'entrée MCP Zoo Code et les\n"
                      "modes personnalisés VibeZoo pour les outils sélectionnés.",
        /* rows_label */ "Options",
        /* rows */ kInstallFlagsFr,
        /* row_count */ std::size(kInstallFlagsFr),
        /* note */ "Cette commande ne supprime JAMAIS de données utilisateur et écrit toujours\n"
                   "des sauvegardes .bak avant de modifier des fichiers.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Utilisation : vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Supprime l'entrée MCP vibezoo de mcp_settings.json et les blocs de modes\n"
                      "personnalisés VibeZoo de custom_modes.yaml.",
        /* rows_label */ "Options",
        /* rows */ kUninstallFlagsFr,
        /* row_count */ std::size(kUninstallFlagsFr),
        /* note */ "Supprime : l'entrée MCP vibezoo et les modes personnalisés VibeZoo.\n"
                   "Conserve : vibezoo.exe, %VIBEZOO_HOME% (config, registre d'erreurs), les\n"
                   "entrées MCP étrangères et les modes personnalisés étrangers. Une sauvegarde\n"
                   ".bak est écrite avant chaque fichier modifié.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Utilisation : vibezoo doctor [flags]",
        /* summary */ "Diagnostic en lecture seule : exécute 9 vérifications et rapporte\n"
                      "healthy|degraded|critical. N'écrit jamais sur le disque.",
        /* rows_label */ "Options",
        /* rows */ kDoctorFlagsFr,
        /* row_count */ std::size(kDoctorFlagsFr),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Utilisation : vibezoo list-tools [flags]",
        /* summary */ "Liste les 6 outils MCP vz_* avec leurs actions, statut et résumé.",
        /* rows_label */ "Options",
        /* rows */ kListToolsFlagsFr,
        /* row_count */ std::size(kListToolsFlagsFr),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Utilisation : vibezoo config default|validate",
        /* summary */ "Inspecte la configuration active et valide %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Sous-commandes",
        /* rows */ kConfigSubcommandsFr,
        /* row_count */ std::size(kConfigSubcommandsFr),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Utilisation : vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Gère le registre local d'erreurs. mark-auto-fix enregistre si une tentative\n"
                      "de correction automatique pour une entrée a réussi.",
        /* rows_label */ "Options (mark-auto-fix)",
        /* rows */ kErrorFlagsFr,
        /* row_count */ std::size(kErrorFlagsFr),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Utilisation : vibezoo --version [--json]",
        /* summary */ "Affiche la version de VibeZoo. --json affiche "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Options",
        /* rows */ kVersionFlagsFr,
        /* row_count */ std::size(kVersionFlagsFr),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogFr = {
    /* tag */ "fr",
    /* labels */ &kLabelsFr,
    /* pages */ kPagesFr,
    /* page_count */ std::size(kPagesFr),
    /* commands */ kCommandsFr,
    /* command_count */ std::size(kCommandsFr),
};

}  // namespace vibezoo::i18n::locales
