// VibeZoo native -- Polish help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsPl = {
    /* tagline */ " — natywny serwer MCP i zestaw narzędzi dla Zoo Code",
    /* usage */ "Użycie: vibezoo <command> [flags]",
    /* label_commands */ "Polecenia",
    /* label_flags */ "Opcje",
    /* label_subcommands */ "Podpolecenia",
    /* label_mark_auto_fix_flags */ "Opcje (mark-auto-fix)",
    /* label_example */ "Przykład",
    /* footer */ "Uruchom \"vibezoo <command> --help\", aby zobaczyć opcje danego polecenia.",
    /* docs */ "Dokumentacja: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsPl[] = {
    {"serve-stdio", "Uruchamia serwer MCP stdio (Zoo Code łączy się tutaj)"},
    {"install", "Instaluje lub aktualizuje plik binarny, wpis MCP Zoo Code i tryby niestandardowe"},
    {"uninstall", "Usuwa wpis MCP vibezoo i tryby niestandardowe VibeZoo"},
    {"doctor", "Kontrola stanu tylko do odczytu (9 sprawdzeń; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Wyświetla 6 narzędzi MCP vz_* (--json)"},
    {"config default", "Wypisuje wbudowany domyślny config.json"},
    {"config validate", "Sprawdza %VIBEZOO_HOME%\\config.json"},
    {"error", "Zarządza lokalnym rejestrem błędów (mark-auto-fix)"},
    {"--version", "Wypisuje wersję (--json dla formatu czytelnego maszynowo)"},
};

inline constexpr HelpRowL kInstallFlagsPl[] = {
    {"--tools <target>",
     "Cel(e): all|zoo-code|antigravity|claude-code|cursor|cline (domyślnie: all)"},
    {"--workspace <dir>",
     "Korzeń workspace podawany w podsumowaniu instalacji (bez zapisów)"},
    {"--clean-project <dir>", "Usuwa wpis vibezoo z <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Zastępuje katalog, który otrzymuje vibezoo.exe"},
    {"--zoo-settings <path>",
     "Jawna ścieżka do mcp_settings.json Zoo Code (lub jego katalog)"},
    {"--no-modes", "Pomija custom_modes.yaml (tryby niestandardowe VibeZoo)"},
    {"--dry-run", "Pokazuje plan bez zapisywania żadnych plików"},
    {"--force", "Instaluje ponownie, nawet gdy plik binarny jest aktualny"},
    {"--json", "Wypisuje raport JSON czytelny maszynowo"},
    {"-h, --help", "Pokazuje tę pomoc"},
};

inline constexpr HelpRowL kUninstallFlagsPl[] = {
    {"--tools <target>",
     "Cel(e): all|zoo-code|antigravity|claude-code|cursor|cline (wymagane)"},
    {"--zoo-settings <path>",
     "Jawna ścieżka do mcp_settings.json Zoo Code (lub jego katalog)"},
    {"--json", "Wypisuje raport JSON czytelny maszynowo"},
    {"-h, --help", "Pokazuje tę pomoc"},
};

inline constexpr HelpRowL kDoctorFlagsPl[] = {
    {"--json", "Wypisuje raport JSON czytelny maszynowo"},
    {"--workspace <dir>",
     "Katalog workspace do sprawdzenia (domyślnie: bieżący katalog)"},
    {"--zoo-settings <path>",
     "Jawna ścieżka do mcp_settings.json Zoo Code (lub jego katalog)"},
    {"-h, --help", "Pokazuje tę pomoc"},
};

inline constexpr HelpRowL kListToolsFlagsPl[] = {
    {"--json", "Wypisuje listę JSON czytelną maszynowo"},
    {"-h, --help", "Pokazuje tę pomoc"},
};

inline constexpr HelpRowL kConfigSubcommandsPl[] = {
    {"default", "Wypisuje wbudowany domyślny config.json"},
    {"validate", "Sprawdza %VIBEZOO_HOME%\\config.json i wypisuje {valid, errors}"},
    {"-h, --help", "Pokazuje tę pomoc"},
};

inline constexpr HelpRowL kErrorFlagsPl[] = {
    {"--entry-id <id>", "Id wpisu w rejestrze błędów"},
    {"--success <true|false>", "Czy próba automatycznej naprawy się powiodła"},
    {"-h, --help", "Pokazuje tę pomoc"},
};

inline constexpr HelpRowL kVersionFlagsPl[] = {
    {"--json", "Wypisuje obiekt JSON czytelny maszynowo"},
    {"-h, --help", "Pokazuje tę pomoc"},
};

inline constexpr HelpPageL kPagesPl[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Użycie: vibezoo serve-stdio",
        /* summary */ "Uruchamia serwer MCP stdio. Czyta żądania JSON-RPC 2.0 rozdzielone\n"
                      "znakami nowej linii (NDJSON) ze stdin, zapisuje odpowiedzi na stdout,\n"
                      "produkuje 0 bajtów na stderr i kończy z kodem 0 przy EOF na stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Użycie: vibezoo install [flags]",
        /* summary */ "Instaluje lub aktualizuje plik binarny vibezoo, wpis MCP Zoo Code\n"
                      "i tryby niestandardowe VibeZoo dla wybranych narzędzi.",
        /* rows_label */ "Opcje",
        /* rows */ kInstallFlagsPl,
        /* row_count */ std::size(kInstallFlagsPl),
        /* note */ "To polecenie NIGDY nie usuwa danych użytkownika i zawsze zapisuje kopie\n"
                   "zapasowe .bak przed zmianą plików.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Użycie: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Usuwa wpis MCP vibezoo z mcp_settings.json oraz bloki trybów\n"
                      "niestandardowych VibeZoo z custom_modes.yaml.",
        /* rows_label */ "Opcje",
        /* rows */ kUninstallFlagsPl,
        /* row_count */ std::size(kUninstallFlagsPl),
        /* note */ "Usuwa: wpis MCP vibezoo i tryby niestandardowe VibeZoo.\n"
                   "Zachowuje: vibezoo.exe, %VIBEZOO_HOME% (config, rejestr błędów), obce wpisy\n"
                   "MCP i obce tryby niestandardowe. Kopia zapasowa .bak jest zapisywana przed\n"
                   "każdym modyfikowanym plikiem.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Użycie: vibezoo doctor [flags]",
        /* summary */ "Kontrola stanu tylko do odczytu: wykonuje 9 sprawdzeń i raportuje\n"
                      "healthy|degraded|critical. Nigdy nie zapisuje na dysku.",
        /* rows_label */ "Opcje",
        /* rows */ kDoctorFlagsPl,
        /* row_count */ std::size(kDoctorFlagsPl),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Użycie: vibezoo list-tools [flags]",
        /* summary */ "Wyświetla 6 narzędzi MCP vz_* wraz z akcjami, statusem i opisem.",
        /* rows_label */ "Opcje",
        /* rows */ kListToolsFlagsPl,
        /* row_count */ std::size(kListToolsFlagsPl),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Użycie: vibezoo config default|validate",
        /* summary */ "Sprawdza aktywną konfigurację i weryfikuje %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Podpolecenia",
        /* rows */ kConfigSubcommandsPl,
        /* row_count */ std::size(kConfigSubcommandsPl),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Użycie: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Zarządza lokalnym rejestrem błędów. mark-auto-fix zapisuje, czy próba\n"
                      "automatycznej naprawy dla wpisu się powiodła.",
        /* rows_label */ "Opcje (mark-auto-fix)",
        /* rows */ kErrorFlagsPl,
        /* row_count */ std::size(kErrorFlagsPl),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Użycie: vibezoo --version [--json]",
        /* summary */ "Wypisuje wersję VibeZoo. --json wypisuje "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Opcje",
        /* rows */ kVersionFlagsPl,
        /* row_count */ std::size(kVersionFlagsPl),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogPl = {
    /* tag */ "pl",
    /* labels */ &kLabelsPl,
    /* pages */ kPagesPl,
    /* page_count */ std::size(kPagesPl),
    /* commands */ kCommandsPl,
    /* command_count */ std::size(kCommandsPl),
};

}  // namespace vibezoo::i18n::locales
