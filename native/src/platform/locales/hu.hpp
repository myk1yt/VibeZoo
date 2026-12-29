// VibeZoo native -- Hungarian help catalog.
// Mirrors en.hpp; empty fields fall back to the English catalog.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsHu = {
    /* tagline */ " — natív MCP-kiszolgáló és eszközkészlet a Zoo Code-hoz",
    /* usage */ "Használat: vibezoo <command> [flags]",
    /* label_commands */ "Parancsok",
    /* label_flags */ "Kapcsolók",
    /* label_subcommands */ "Alparancsok",
    /* label_mark_auto_fix_flags */ "Kapcsolók (mark-auto-fix)",
    /* label_example */ "Példa",
    /* footer */ "A parancsra jellemző kapcsolókért futtassa: \"vibezoo <command> --help\".",
    /* docs */ "Dokumentáció: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsHu[] = {
    {"serve-stdio", "MCP stdio kiszolgáló futtatása (a Zoo Code ide csatlakozik)"},
    {"install", "A bináris, a Zoo Code MCP-bejegyzés és a custom modes telepítése vagy frissítése"},
    {"uninstall", "A vibezoo MCP-bejegyzés és a VibeZoo custom modes eltávolítása"},
    {"doctor", "Csak olvasható állapotellenőrzés (9 ellenőrzés; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "A 6 vz_* MCP-eszköz listázása (--json)"},
    {"config default", "A beépített alapértelmezett config.json kiírása"},
    {"config validate", "A %VIBEZOO_HOME%\\config.json ellenőrzése"},
    {"error", "A helyi hibaregiszter kezelése (mark-auto-fix)"},
    {"--version", "Verzió kiírása (--json a géppel olvasható formátumhoz)"},
};

inline constexpr HelpRowL kInstallFlagsHu[] = {
    {"--tools <target>",
     "Cél(ok): all|zoo-code|antigravity|claude-code|cursor|cline (alapértelmezés: all)"},
    {"--workspace <dir>",
     "A telepítési összegzésben szereplő munkaterület gyökere (nem ír fájlokat)"},
    {"--clean-project <dir>", "A vibezoo bejegyzés eltávolítása a(z) <dir>\\.roo\\mcp.json fájlból"},
    {"--bin-dir <dir>", "A vibezoo.exe fájlt fogadó könyvtár felülbírálása"},
    {"--zoo-settings <path>",
     "Explicit Zoo Code mcp_settings.json útvonal (vagy a könyvtára)"},
    {"--no-modes", "A custom_modes.yaml kihagyása (VibeZoo custom modes)"},
    {"--dry-run", "A terv jelentése fájlok írása nélkül"},
    {"--force", "Újratelepítés akkor is, ha a bináris már naprakész"},
    {"--json", "Géppel olvasható JSON jelentés kiírása"},
    {"-h, --help", "Ezen súgó megjelenítése"},
};

inline constexpr HelpRowL kUninstallFlagsHu[] = {
    {"--tools <target>",
     "Cél(ok): all|zoo-code|antigravity|claude-code|cursor|cline (kötelező)"},
    {"--zoo-settings <path>",
     "Explicit Zoo Code mcp_settings.json útvonal (vagy a könyvtára)"},
    {"--json", "Géppel olvasható JSON jelentés kiírása"},
    {"-h, --help", "Ezen súgó megjelenítése"},
};

inline constexpr HelpRowL kDoctorFlagsHu[] = {
    {"--json", "Géppel olvasható JSON jelentés kiírása"},
    {"--workspace <dir>",
     "Vizsgálandó munkaterület-könyvtár (alapértelmezés: aktuális könyvtár)"},
    {"--zoo-settings <path>",
     "Explicit Zoo Code mcp_settings.json útvonal (vagy a könyvtára)"},
    {"-h, --help", "Ezen súgó megjelenítése"},
};

inline constexpr HelpRowL kListToolsFlagsHu[] = {
    {"--json", "Géppel olvasható JSON lista kiírása"},
    {"-h, --help", "Ezen súgó megjelenítése"},
};

inline constexpr HelpRowL kConfigSubcommandsHu[] = {
    {"default", "A beépített alapértelmezett config.json kiírása"},
    {"validate", "A %VIBEZOO_HOME%\\config.json ellenőrzése és a {valid, errors} kiírása"},
    {"-h, --help", "Ezen súgó megjelenítése"},
};

inline constexpr HelpRowL kErrorFlagsHu[] = {
    {"--entry-id <id>", "A hibaregiszter-bejegyzés azonosítója"},
    {"--success <true|false>", "Sikeres volt-e az automatikus javítási kísérlet"},
    {"-h, --help", "Ezen súgó megjelenítése"},
};

inline constexpr HelpRowL kVersionFlagsHu[] = {
    {"--json", "Géppel olvasható JSON objektum kiírása"},
    {"-h, --help", "Ezen súgó megjelenítése"},
};

inline constexpr HelpPageL kPagesHu[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Használat: vibezoo serve-stdio",
        /* summary */ "MCP stdio kiszolgáló futtatása. Újsorral elválasztott JSON-RPC 2.0 "
                     "(NDJSON)\nkéréseket olvas a stdin-ből, a válaszokat a stdout-ra írja, "
                     "0 bájtot ír az stderr-re,\nés 0 kilépési kóddal lép ki a stdin EOF-jekor.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Használat: vibezoo install [flags]",
        /* summary */ "A vibezoo bináris, a Zoo Code MCP-bejegyzés és a VibeZoo custom modes "
                     "telepítése\nvagy frissítése a kiválasztott eszközökhöz.",
        /* rows_label */ "Kapcsolók",
        /* rows */ kInstallFlagsHu,
        /* row_count */ std::size(kInstallFlagsHu),
        /* note */ "Ez a parancs SOHA nem töröl felhasználói adatokat, és mindig ír .bak "
                   "biztonsági mentést\na fájlok módosítása előtt.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Használat: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Eltávolítja a vibezoo MCP-bejegyzést az mcp_settings.json fájlból és a "
                     "VibeZoo\ncustom mode blokkokat a custom_modes.yaml fájlból.",
        /* rows_label */ "Kapcsolók",
        /* rows */ kUninstallFlagsHu,
        /* row_count */ std::size(kUninstallFlagsHu),
        /* note */ "Eltávolítja: a vibezoo MCP-bejegyzést és a VibeZoo custom modes elemeket.\n"
                   "Megtartja: vibezoo.exe, %VIBEZOO_HOME% (config, hibaregiszter), idegen MCP\n"
                   "bejegyzések és idegen custom modes. Minden módosított fájl előtt .bak\n"
                   "biztonsági mentés készül.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Használat: vibezoo doctor [flags]",
        /* summary */ "Csak olvasható állapotellenőrzés: 9 ellenőrzést futtat, és "
                     "healthy|degraded|critical\nállapotot jelent. Sosem ír lemezre.",
        /* rows_label */ "Kapcsolók",
        /* rows */ kDoctorFlagsHu,
        /* row_count */ std::size(kDoctorFlagsHu),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Használat: vibezoo list-tools [flags]",
        /* summary */ "A 6 vz_* MCP-eszköz listázása azok akcióival, állapotával és összegzésével.",
        /* rows_label */ "Kapcsolók",
        /* rows */ kListToolsFlagsHu,
        /* row_count */ std::size(kListToolsFlagsHu),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Használat: vibezoo config default|validate",
        /* summary */ "Az aktív konfiguráció megtekintése és a %VIBEZOO_HOME%\\config.json "
                     "ellenőrzése.",
        /* rows_label */ "Alparancsok",
        /* rows */ kConfigSubcommandsHu,
        /* row_count */ std::size(kConfigSubcommandsHu),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Használat: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "A helyi hibaregiszter kezelése. A mark-auto-fix rögzíti, hogy egy "
                     "bejegyzés\nautomatikus javítási kísérlete sikeres volt-e.",
        /* rows_label */ "Kapcsolók (mark-auto-fix)",
        /* rows */ kErrorFlagsHu,
        /* row_count */ std::size(kErrorFlagsHu),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Használat: vibezoo --version [--json]",
        /* summary */ "A VibeZoo verzió kiírása. A --json a "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"} értékeket írja ki.",
        /* rows_label */ "Kapcsolók",
        /* rows */ kVersionFlagsHu,
        /* row_count */ std::size(kVersionFlagsHu),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogHu = {
    /* tag */ "hu",
    /* labels */ &kLabelsHu,
    /* pages */ kPagesHu,
    /* page_count */ std::size(kPagesHu),
    /* commands */ kCommandsHu,
    /* command_count */ std::size(kCommandsHu),
};

}  // namespace vibezoo::i18n::locales
