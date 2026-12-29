// VibeZoo native -- Hebrew help catalog.
// Mirrors en.hpp; empty fields fall back to the English catalog.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsHe = {
    /* tagline */ " — שרת MCP נייטיב וערכת כלים עבור Zoo Code",
    /* usage */ "שימוש: vibezoo <command> [flags]",
    /* label_commands */ "פקודות",
    /* label_flags */ "אפשרויות",
    /* label_subcommands */ "תתי-פקודות",
    /* label_mark_auto_fix_flags */ "אפשרויות (mark-auto-fix)",
    /* label_example */ "דוגמה",
    /* footer */ "הריצו \"vibezoo <command> --help\" כדי להציג את האפשרויות הייחודיות לכל פקודה.",
    /* docs */ "תיעוד: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsHe[] = {
    {"serve-stdio", "הרצת שרת ה-MCP דרך stdio (Zoo Code מתחבר לכאן)"},
    {"install", "התקנה או שדרוג של הקובץ הבינרי, רשומת ה-MCP ב-Zoo Code והמצבים המותאמים"},
    {"uninstall", "הסרת רשומת ה-MCP של vibezoo והמצבים המותאמים של VibeZoo"},
    {"doctor", "בדיקת תקינות לקריאה בלבד (9 בדיקות; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "הצגת רשימה של 6 כלי ה-MCP מסוג vz_* (--json)"},
    {"config default", "הדפסת config.json ברירת המחדל המובנית"},
    {"config validate", "אימות %VIBEZOO_HOME%\\config.json"},
    {"error", "ניהול מאגר השגיאות המקומי (mark-auto-fix)"},
    {"--version", "הדפסת הגרסה (--json לפלט שקריא למכונה)"},
};

inline constexpr HelpRowL kInstallFlagsHe[] = {
    {"--tools <target>",
     "יעד או יעדים: all|zoo-code|antigravity|claude-code|cursor|cline (ברירת מחדל: all)"},
    {"--workspace <dir>",
     "שורש סביבת העבודה שמדווח בסיכום ההתקנה (ללא כתיבה)"},
    {"--clean-project <dir>", "הסרת רשומת vibezoo מ-<dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "עקיפת התיקייה שמקבלת את vibezoo.exe"},
    {"--zoo-settings <path>",
     "נתיב מפורש לקובץ mcp_settings.json של Zoo Code (או התיקייה שבה הוא נמצא)"},
    {"--no-modes", "דילוג על custom_modes.yaml (המצבים המותאמים של VibeZoo)"},
    {"--dry-run", "הצגת התוכנית מבלי לכתוב קבצים"},
    {"--force", "התקנה מחדש גם כשהקובץ הבינרי כבר מעודכן"},
    {"--json", "הדפסת דוח ה-JSON הקריא למכונה"},
    {"-h, --help", "הצגת עזרה זו"},
};

inline constexpr HelpRowL kUninstallFlagsHe[] = {
    {"--tools <target>",
     "יעד או יעדים: all|zoo-code|antigravity|claude-code|cursor|cline (חובה)"},
    {"--zoo-settings <path>",
     "נתיב מפורש לקובץ mcp_settings.json של Zoo Code (או התיקייה שבה הוא נמצא)"},
    {"--json", "הדפסת דוח ה-JSON הקריא למכונה"},
    {"-h, --help", "הצגת עזרה זו"},
};

inline constexpr HelpRowL kDoctorFlagsHe[] = {
    {"--json", "הדפסת דוח ה-JSON הקריא למכונה"},
    {"--workspace <dir>",
     "תיקיית סביבת העבודה לבדיקה (ברירת מחדל: התיקייה הנוכחית)"},
    {"--zoo-settings <path>",
     "נתיב מפורש לקובץ mcp_settings.json של Zoo Code (או התיקייה שבה הוא נמצא)"},
    {"-h, --help", "הצגת עזרה זו"},
};

inline constexpr HelpRowL kListToolsFlagsHe[] = {
    {"--json", "הדפסת רשימת ה-JSON הקריאה למכונה"},
    {"-h, --help", "הצגת עזרה זו"},
};

inline constexpr HelpRowL kConfigSubcommandsHe[] = {
    {"default", "הדפסת config.json ברירת המחדל המובנית"},
    {"validate", "אימות %VIBEZOO_HOME%\\config.json והדפסת {valid, errors}"},
    {"-h, --help", "הצגת עזרה זו"},
};

inline constexpr HelpRowL kErrorFlagsHe[] = {
    {"--entry-id <id>", "מזהה רשומה במאגר השגיאות"},
    {"--success <true|false>", "האם ניסיון התיקון האוטומטי הצליח"},
    {"-h, --help", "הצגת עזרה זו"},
};

inline constexpr HelpRowL kVersionFlagsHe[] = {
    {"--json", "הדפסת אובייקט ה-JSON הקריא למכונה"},
    {"-h, --help", "הצגת עזרה זו"},
};

inline constexpr HelpPageL kPagesHe[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "שימוש: vibezoo serve-stdio",
        /* summary */ "הרצת שרת ה-MCP דרך stdio. קורא בקשות JSON-RPC 2.0 מופרדות בשורות "
                     "חדשות (NDJSON)\nמ-stdin, כותב תשובות ל-stdout, לא מפיק אף בייט "
                     "ב-stderr,\nויוצא עם קוד 0 כאשר stdin מגיע ל-EOF.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "שימוש: vibezoo install [flags]",
        /* summary */ "התקנה או שדרוג של הקובץ הבינרי vibezoo, רשומת ה-MCP ב-Zoo Code "
                     "והמצבים המותאמים\nשל VibeZoo עבור הכלים שנבחרו.",
        /* rows_label */ "אפשרויות",
        /* rows */ kInstallFlagsHe,
        /* row_count */ std::size(kInstallFlagsHe),
        /* note */ "פקודה זו לעולם אינה מוחקת נתוני משתמש, ותמיד נכתב גיבוי .bak\nלפני שינוי קבצים.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "שימוש: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "הסרת רשומת ה-MCP של vibezoo מ-mcp_settings.json ובלוקי המצבים "
                     "המותאמים\nשל VibeZoo מ-custom_modes.yaml.",
        /* rows_label */ "אפשרויות",
        /* rows */ kUninstallFlagsHe,
        /* row_count */ std::size(kUninstallFlagsHe),
        /* note */ "מסיר: את רשומת ה-MCP של vibezoo והמצבים המותאמים של VibeZoo.\n"
                   "משאיר: את vibezoo.exe, את %VIBEZOO_HOME% (config, מאגר השגיאות), "
                   "רשומות MCP זרות\nומצבים מותאמים זרים. נכתב גיבוי .bak לפני כל קובץ "
                   "שמשתנה.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "שימוש: vibezoo doctor [flags]",
        /* summary */ "בדיקת תקינות לקריאה בלבד: מריץ 9 בדיקות ומדווח "
                     "healthy|degraded|critical.\nלעולם אינו כותב לדיסק.",
        /* rows_label */ "אפשרויות",
        /* rows */ kDoctorFlagsHe,
        /* row_count */ std::size(kDoctorFlagsHe),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "שימוש: vibezoo list-tools [flags]",
        /* summary */ "הצגת 6 כלי ה-MCP מסוג vz_* עם הפעולות, המצב והתקציר של כל אחד מהם.",
        /* rows_label */ "אפשרויות",
        /* rows */ kListToolsFlagsHe,
        /* row_count */ std::size(kListToolsFlagsHe),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "שימוש: vibezoo config default|validate",
        /* summary */ "בדיקת התצורה הפעילה ואימות %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "תתי-פקודות",
        /* rows */ kConfigSubcommandsHe,
        /* row_count */ std::size(kConfigSubcommandsHe),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "שימוש: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "ניהול מאגר השגיאות המקומי. mark-auto-fix רושם אם ניסיון התיקון "
                     "האוטומטי\nשל רשומה הצליח.",
        /* rows_label */ "אפשרויות (mark-auto-fix)",
        /* rows */ kErrorFlagsHe,
        /* row_count */ std::size(kErrorFlagsHe),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "שימוש: vibezoo --version [--json]",
        /* summary */ "הדפסת גרסת VibeZoo. --json מדפיס "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "אפשרויות",
        /* rows */ kVersionFlagsHe,
        /* row_count */ std::size(kVersionFlagsHe),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogHe = {
    /* tag */ "he",
    /* labels */ &kLabelsHe,
    /* pages */ kPagesHe,
    /* page_count */ std::size(kPagesHe),
    /* commands */ kCommandsHe,
    /* command_count */ std::size(kCommandsHe),
};

}  // namespace vibezoo::i18n::locales
