// VibeZoo native -- Arabic help catalog.
// Mirrors en.hpp; empty fields fall back to the English catalog.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsAr = {
    /* tagline */ " — خادم MCP أصلي ومجموعة أدوات لـ Zoo Code",
    /* usage */ "الاستخدام: vibezoo <command> [flags]",
    /* label_commands */ "الأوامر",
    /* label_flags */ "الخيارات",
    /* label_subcommands */ "الأوامر الفرعية",
    /* label_mark_auto_fix_flags */ "الخيارات (mark-auto-fix)",
    /* label_example */ "مثال",
    /* footer */ "شغّل \"vibezoo <command> --help\" لعرض الخيارات الخاصة بكل أمر.",
    /* docs */ "التوثيق: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsAr[] = {
    {"serve-stdio", "تشغيل خادم MCP عبر stdio (يتصل Zoo Code هنا)"},
    {"install", "تثبيت أو ترقية الملف الثنائي ومدخل MCP في Zoo Code والأوضاع المخصصة"},
    {"uninstall", "إزالة مدخل MCP الخاص بـ vibezoo والأوضاع المخصصة لـ VibeZoo"},
    {"doctor", "فحص صحة للقراءة فقط (9 فحوصات؛ --json، --workspace <dir>، --zoo-settings <path>)"},
    {"list-tools", "سرد أدوات MCP الست vz_* (--json)"},
    {"config default", "طباعة config.json الافتراضي المدمج"},
    {"config validate", "التحقق من %VIBEZOO_HOME%\\config.json"},
    {"error", "إدارة سجل الأخطاء المحلي (mark-auto-fix)"},
    {"--version", "طباعة الإصدار (--json للحصول على تنسيق قابل للقراءة آليًا)"},
};

inline constexpr HelpRowL kInstallFlagsAr[] = {
    {"--tools <target>",
     "الهدف أو الأهداف: all|zoo-code|antigravity|claude-code|cursor|cline (الافتراضي: all)"},
    {"--workspace <dir>",
     "جذر مساحة العمل المذكور في ملخص التثبيت (دون كتابة ملفات)"},
    {"--clean-project <dir>", "إزالة مدخل vibezoo من <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "تجاوز الدليل الذي يستقبل vibezoo.exe"},
    {"--zoo-settings <path>",
     "مسار صريح لملف mcp_settings.json الخاص بـ Zoo Code (أو الدليل الذي يقع فيه)"},
    {"--no-modes", "تخطي custom_modes.yaml (الأوضاع المخصصة لـ VibeZoo)"},
    {"--dry-run", "عرض الخطة دون كتابة أي ملفات"},
    {"--force", "إعادة التثبيت حتى إذا كان الملف الثنائي محدثًا بالفعل"},
    {"--json", "طباعة تقرير JSON القابل للقراءة آليًا"},
    {"-h, --help", "عرض هذه المساعدة"},
};

inline constexpr HelpRowL kUninstallFlagsAr[] = {
    {"--tools <target>",
     "الهدف أو الأهداف: all|zoo-code|antigravity|claude-code|cursor|cline (مطلوب)"},
    {"--zoo-settings <path>",
     "مسار صريح لملف mcp_settings.json الخاص بـ Zoo Code (أو الدليل الذي يقع فيه)"},
    {"--json", "طباعة تقرير JSON القابل للقراءة آليًا"},
    {"-h, --help", "عرض هذه المساعدة"},
};

inline constexpr HelpRowL kDoctorFlagsAr[] = {
    {"--json", "طباعة تقرير JSON القابل للقراءة آليًا"},
    {"--workspace <dir>",
     "دليل مساحة العمل المراد فحصه (الافتراضي: الدليل الحالي)"},
    {"--zoo-settings <path>",
     "مسار صريح لملف mcp_settings.json الخاص بـ Zoo Code (أو الدليل الذي يقع فيه)"},
    {"-h, --help", "عرض هذه المساعدة"},
};

inline constexpr HelpRowL kListToolsFlagsAr[] = {
    {"--json", "طباعة قائمة JSON القابلة للقراءة آليًا"},
    {"-h, --help", "عرض هذه المساعدة"},
};

inline constexpr HelpRowL kConfigSubcommandsAr[] = {
    {"default", "طباعة config.json الافتراضي المدمج"},
    {"validate", "التحقق من %VIBEZOO_HOME%\\config.json وطباعة {valid, errors}"},
    {"-h, --help", "عرض هذه المساعدة"},
};

inline constexpr HelpRowL kErrorFlagsAr[] = {
    {"--entry-id <id>", "معرّف إدخال في سجل الأخطاء"},
    {"--success <true|false>", "ما إذا كانت محاولة الإصلاح التلقائي قد نجحت"},
    {"-h, --help", "عرض هذه المساعدة"},
};

inline constexpr HelpRowL kVersionFlagsAr[] = {
    {"--json", "طباعة كائن JSON القابل للقراءة آليًا"},
    {"-h, --help", "عرض هذه المساعدة"},
};

inline constexpr HelpPageL kPagesAr[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "الاستخدام: vibezoo serve-stdio",
        /* summary */ "تشغيل خادم MCP عبر stdio. يقرأ طلبات JSON-RPC 2.0 المفصولة بأسطر "
                     "جديدة (NDJSON)\nمن stdin، ويكتب الردود إلى stdout، ولا ينتج أي بايت "
                     "في stderr،\nويخرج بالرمز 0 عند انتهاء stdin (EOF).",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "الاستخدام: vibezoo install [flags]",
        /* summary */ "تثبيت أو ترقية الملف الثنائي vibezoo ومدخل MCP في Zoo Code "
                     "والأوضاع المخصصة\nلـ VibeZoo للأدوات المحددة.",
        /* rows_label */ "الخيارات",
        /* rows */ kInstallFlagsAr,
        /* row_count */ std::size(kInstallFlagsAr),
        /* note */ "لا يحذف هذا الأمر بيانات المستخدم أبدًا، ويكتب دائمًا نسخًا احتياطية "
                   ".bak\nقبل تعديل الملفات.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "الاستخدام: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "إزالة مدخل MCP الخاص بـ vibezoo من mcp_settings.json وإزالة كتل "
                     "الأوضاع المخصصة\nلـ VibeZoo من custom_modes.yaml.",
        /* rows_label */ "الخيارات",
        /* rows */ kUninstallFlagsAr,
        /* row_count */ std::size(kUninstallFlagsAr),
        /* note */ "يزيل: مدخل MCP الخاص بـ vibezoo والأوضاع المخصصة لـ VibeZoo.\n"
                   "يُبقي: vibezoo.exe و%VIBEZOO_HOME% (config، سجل الأخطاء) ومدخلات MCP "
                   "الخارجية\nوالأوضاع المخصصة الخارجية. تُكتب نسخة احتياطية .bak قبل "
                   "تعديل كل ملف.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "الاستخدام: vibezoo doctor [flags]",
        /* summary */ "فحص صحة للقراءة فقط: ينفذ 9 فحوصات ويبلغ عن "
                     "healthy|degraded|critical.\nلا يكتب على القرص أبدًا.",
        /* rows_label */ "الخيارات",
        /* rows */ kDoctorFlagsAr,
        /* row_count */ std::size(kDoctorFlagsAr),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "الاستخدام: vibezoo list-tools [flags]",
        /* summary */ "يسرد أدوات MCP الست vz_* مع الإجراءات والحالة والملخص لكل منها.",
        /* rows_label */ "الخيارات",
        /* rows */ kListToolsFlagsAr,
        /* row_count */ std::size(kListToolsFlagsAr),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "الاستخدام: vibezoo config default|validate",
        /* summary */ "فحص التكوين النشط والتحقق من %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "الأوامر الفرعية",
        /* rows */ kConfigSubcommandsAr,
        /* row_count */ std::size(kConfigSubcommandsAr),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "الاستخدام: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "إدارة سجل الأخطاء المحلي. يسجل mark-auto-fix ما إذا كانت محاولة "
                     "الإصلاح التلقائي\nلأحد الإدخالات قد نجحت.",
        /* rows_label */ "الخيارات (mark-auto-fix)",
        /* rows */ kErrorFlagsAr,
        /* row_count */ std::size(kErrorFlagsAr),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "الاستخدام: vibezoo --version [--json]",
        /* summary */ "طباعة إصدار VibeZoo. يطبع --json القيم "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "الخيارات",
        /* rows */ kVersionFlagsAr,
        /* row_count */ std::size(kVersionFlagsAr),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogAr = {
    /* tag */ "ar",
    /* labels */ &kLabelsAr,
    /* pages */ kPagesAr,
    /* page_count */ std::size(kPagesAr),
    /* commands */ kCommandsAr,
    /* command_count */ std::size(kCommandsAr),
};

}  // namespace vibezoo::i18n::locales
