// VibeZoo native -- Bulgarian help catalog.
// Mirrors en.hpp; empty fields fall back to the English catalog.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsBg = {
    /* tagline */ " — нативен MCP сървър и набор от инструменти за Zoo Code",
    /* usage */ "Употреба: vibezoo <command> [flags]",
    /* label_commands */ "Команди",
    /* label_flags */ "Флагове",
    /* label_subcommands */ "Подкоманди",
    /* label_mark_auto_fix_flags */ "Флагове (mark-auto-fix)",
    /* label_example */ "Пример",
    /* footer */ "Изпълнете \"vibezoo <command> --help\" за флаговете на конкретна команда.",
    /* docs */ "Документация: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsBg[] = {
    {"serve-stdio", "Стартира MCP stdio сървъра (Zoo Code се свързва тук)"},
    {"install", "Инсталира или обновява бинарния файл, MCP записа в Zoo Code и custom modes"},
    {"uninstall", "Премахва MCP записа за vibezoo и custom modes на VibeZoo"},
    {"doctor", "Проверка на състоянието само за четене (9 проверки; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Извежда 6-те MCP инструмента vz_* (--json)"},
    {"config default", "Отпечатва вградения config.json по подразбиране"},
    {"config validate", "Проверява %VIBEZOO_HOME%\\config.json"},
    {"error", "Управление на локалния регистър на грешките (mark-auto-fix)"},
    {"--version", "Отпечатва версията (--json за машинно четим формат)"},
};

inline constexpr HelpRowL kInstallFlagsBg[] = {
    {"--tools <target>",
     "Цел(и): all|zoo-code|antigravity|claude-code|cursor|cline (по подразбиране: all)"},
    {"--workspace <dir>",
     "Корен на работното пространство, който се показва в обобщението на инсталацията "
     "(без запис)"},
    {"--clean-project <dir>", "Премахва записа за vibezoo от <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Заменя директорията, която получава vibezoo.exe"},
    {"--zoo-settings <path>",
     "Изричен път до mcp_settings.json на Zoo Code (или директорията му)"},
    {"--no-modes", "Пропуска custom_modes.yaml (custom modes на VibeZoo)"},
    {"--dry-run", "Докладва плана без да записва файлове"},
    {"--force", "Преинсталира, дори когато бинарният файл е актуален"},
    {"--json", "Отпечатва машинно четимия JSON отчет"},
    {"-h, --help", "Показва тази помощ"},
};

inline constexpr HelpRowL kUninstallFlagsBg[] = {
    {"--tools <target>",
     "Цел(и): all|zoo-code|antigravity|claude-code|cursor|cline (задължително)"},
    {"--zoo-settings <path>",
     "Изричен път до mcp_settings.json на Zoo Code (или директорията му)"},
    {"--json", "Отпечатва машинно четимия JSON отчет"},
    {"-h, --help", "Показва тази помощ"},
};

inline constexpr HelpRowL kDoctorFlagsBg[] = {
    {"--json", "Отпечатва машинно четимия JSON отчет"},
    {"--workspace <dir>",
     "Директория на работното пространство за проверка (по подразбиране: текущата "
     "директория)"},
    {"--zoo-settings <path>",
     "Изричен път до mcp_settings.json на Zoo Code (или директорията му)"},
    {"-h, --help", "Показва тази помощ"},
};

inline constexpr HelpRowL kListToolsFlagsBg[] = {
    {"--json", "Отпечатва машинно четимия JSON списък"},
    {"-h, --help", "Показва тази помощ"},
};

inline constexpr HelpRowL kConfigSubcommandsBg[] = {
    {"default", "Отпечатва вградения config.json по подразбиране"},
    {"validate", "Проверява %VIBEZOO_HOME%\\config.json и отпечатва {valid, errors}"},
    {"-h, --help", "Показва тази помощ"},
};

inline constexpr HelpRowL kErrorFlagsBg[] = {
    {"--entry-id <id>", "Идентификатор на запис в регистъра на грешките"},
    {"--success <true|false>", "Дали опитът за автоматично поправяне е успял"},
    {"-h, --help", "Показва тази помощ"},
};

inline constexpr HelpRowL kVersionFlagsBg[] = {
    {"--json", "Отпечатва машинно четимия JSON обект"},
    {"-h, --help", "Показва тази помощ"},
};

inline constexpr HelpPageL kPagesBg[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Употреба: vibezoo serve-stdio",
        /* summary */ "Стартира MCP stdio сървъра. Чете заявки JSON-RPC 2.0, разделени с нов ред "
                     "(NDJSON),\nот stdin, записва отговорите в stdout, не извежда нищо в stderr\n"
                     "и излиза с код 0 при EOF на stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Употреба: vibezoo install [flags]",
        /* summary */ "Инсталира или обновява бинарния файл vibezoo, MCP записа в Zoo Code "
                     "и custom modes\nна VibeZoo за избраните инструменти.",
        /* rows_label */ "Флагове",
        /* rows */ kInstallFlagsBg,
        /* row_count */ std::size(kInstallFlagsBg),
        /* note */ "Тази команда НИКОГА не изтрива потребителски данни и винаги записва .bak "
                   "резервни копия,\nпреди да променя файлове.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Употреба: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Премахва MCP записа за vibezoo от mcp_settings.json и блоковете custom "
                     "mode на\nVibeZoo от custom_modes.yaml.",
        /* rows_label */ "Флагове",
        /* rows */ kUninstallFlagsBg,
        /* row_count */ std::size(kUninstallFlagsBg),
        /* note */ "Премахва: MCP записа за vibezoo и custom modes на VibeZoo.\n"
                   "Запазва: vibezoo.exe, %VIBEZOO_HOME% (config, регистър на грешките), "
                   "чужди MCP\nзаписи и чужди custom modes. Преди всеки променен файл се "
                   "записва .bak\nрезервно копие.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Употреба: vibezoo doctor [flags]",
        /* summary */ "Проверка само за четене: изпълнява 9 проверки и докладва "
                     "healthy|degraded|critical.\nНикога не записва на диска.",
        /* rows_label */ "Флагове",
        /* rows */ kDoctorFlagsBg,
        /* row_count */ std::size(kDoctorFlagsBg),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Употреба: vibezoo list-tools [flags]",
        /* summary */ "Извежда 6-те MCP инструмента vz_* с техните actions, статус и резюме.",
        /* rows_label */ "Флагове",
        /* rows */ kListToolsFlagsBg,
        /* row_count */ std::size(kListToolsFlagsBg),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Употреба: vibezoo config default|validate",
        /* summary */ "Преглежда активната конфигурация и проверява "
                     "%VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Подкоманди",
        /* rows */ kConfigSubcommandsBg,
        /* row_count */ std::size(kConfigSubcommandsBg),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Употреба: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Управление на локалния регистър на грешките. mark-auto-fix записва дали "
                     "опитът за\nавтоматично поправяне на запис е успял.",
        /* rows_label */ "Флагове (mark-auto-fix)",
        /* rows */ kErrorFlagsBg,
        /* row_count */ std::size(kErrorFlagsBg),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Употреба: vibezoo --version [--json]",
        /* summary */ "Отпечатва версията на VibeZoo. --json отпечатва "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Флагове",
        /* rows */ kVersionFlagsBg,
        /* row_count */ std::size(kVersionFlagsBg),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogBg = {
    /* tag */ "bg",
    /* labels */ &kLabelsBg,
    /* pages */ kPagesBg,
    /* page_count */ std::size(kPagesBg),
    /* commands */ kCommandsBg,
    /* command_count */ std::size(kCommandsBg),
};

}  // namespace vibezoo::i18n::locales
