// VibeZoo native -- Russian help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsRu = {
    /* tagline */ " — нативный MCP-сервер и набор инструментов для Zoo Code",
    /* usage */ "Использование: vibezoo <command> [flags]",
    /* label_commands */ "Команды",
    /* label_flags */ "Флаги",
    /* label_subcommands */ "Подкоманды",
    /* label_mark_auto_fix_flags */ "Флаги (mark-auto-fix)",
    /* label_example */ "Пример",
    /* footer */ "Выполните \"vibezoo <command> --help\" для флагов конкретной команды.",
    /* docs */ "Документация: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsRu[] = {
    {"serve-stdio", "Запустить MCP-сервер stdio (Zoo Code подключается сюда)"},
    {"install", "Установить или обновить бинарный файл, запись Zoo Code в MCP, кастомные режимы"},
    {"uninstall", "Удалить запись vibezoo в MCP и кастомные режимы VibeZoo"},
    {"doctor", "Проверка состояния без изменений (9 проверок; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Вывести список 6 инструментов vz_* MCP (--json)"},
    {"config default", "Вывести встроенный конфиг config.json по умолчанию"},
    {"config validate", "Проверить %VIBEZOO_HOME%\\config.json"},
    {"error", "Управление локальным реестром ошибок (mark-auto-fix)"},
    {"--version", "Вывести версию (--json для машиночитаемого формата)"},
};

inline constexpr HelpRowL kInstallFlagsRu[] = {
    {"--tools <target>",
     "Цели: all|zoo-code|antigravity|claude-code|cursor|cline (по умолчанию: all)"},
    {"--workspace <dir>",
     "Корень рабочей области в сводке установки (без записи)"},
    {"--clean-project <dir>", "Удалить запись vibezoo из <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Переопределить каталог для vibezoo.exe"},
    {"--zoo-settings <path>",
     "Явный путь к mcp_settings.json Zoo Code (или его каталог)"},
    {"--no-modes", "Пропустить custom_modes.yaml (кастомные режимы VibeZoo)"},
    {"--dry-run", "Показать план без записи файлов"},
    {"--force", "Переустановить, даже если бинарный файл уже актуален"},
    {"--json", "Вывести машиночитаемый отчёт JSON"},
    {"-h, --help", "Показать эту справку"},
};

inline constexpr HelpRowL kUninstallFlagsRu[] = {
    {"--tools <target>",
     "Цели: all|zoo-code|antigravity|claude-code|cursor|cline (обязательно)"},
    {"--zoo-settings <path>",
     "Явный путь к mcp_settings.json Zoo Code (или его каталог)"},
    {"--json", "Вывести машиночитаемый отчёт JSON"},
    {"-h, --help", "Показать эту справку"},
};

inline constexpr HelpRowL kDoctorFlagsRu[] = {
    {"--json", "Вывести машиночитаемый отчёт JSON"},
    {"--workspace <dir>",
     "Каталог рабочей области для проверки (по умолчанию: текущий каталог)"},
    {"--zoo-settings <path>",
     "Явный путь к mcp_settings.json Zoo Code (или его каталог)"},
    {"-h, --help", "Показать эту справку"},
};

inline constexpr HelpRowL kListToolsFlagsRu[] = {
    {"--json", "Вывести машиночитаемый список JSON"},
    {"-h, --help", "Показать эту справку"},
};

inline constexpr HelpRowL kConfigSubcommandsRu[] = {
    {"default", "Вывести встроенный конфиг config.json по умолчанию"},
    {"validate", "Проверить %VIBEZOO_HOME%\\config.json и вывести {valid, errors}"},
    {"-h, --help", "Показать эту справку"},
};

inline constexpr HelpRowL kErrorFlagsRu[] = {
    {"--entry-id <id>", "Идентификатор записи в реестре ошибок"},
    {"--success <true|false>", "Успешна ли попытка автоматического исправления"},
    {"-h, --help", "Показать эту справку"},
};

inline constexpr HelpRowL kVersionFlagsRu[] = {
    {"--json", "Вывести машиночитаемый объект JSON"},
    {"-h, --help", "Показать эту справку"},
};

inline constexpr HelpPageL kPagesRu[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Использование: vibezoo serve-stdio",
        /* summary */ "Запустить MCP-сервер stdio. Читает запросы JSON-RPC 2.0, "
                      "разделённые\nновыми строками (NDJSON), из stdin, пишет ответы "
                      "в stdout, не выводит ничего\nв stderr и завершается с кодом 0 "
                      "при EOF stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Использование: vibezoo install [flags]",
        /* summary */ "Установить или обновить бинарный файл vibezoo, запись Zoo Code "
                      "в MCP\nи кастомные режимы VibeZoo для выбранных инструментов.",
        /* rows_label */ "Флаги",
        /* rows */ kInstallFlagsRu,
        /* row_count */ std::size(kInstallFlagsRu),
        /* note */ "Эта команда НИКОГДА не удаляет пользовательские данные и всегда "
                   "создаёт\nрезервные копии .bak перед изменением файлов.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Использование: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Удалить запись vibezoo в MCP из mcp_settings.json и блоки "
                      "кастомных\nрежимов VibeZoo из custom_modes.yaml.",
        /* rows_label */ "Флаги",
        /* rows */ kUninstallFlagsRu,
        /* row_count */ std::size(kUninstallFlagsRu),
        /* note */ "Удаляет: запись vibezoo в MCP и кастомные режимы VibeZoo.\n"
                   "Сохраняет: vibezoo.exe, %VIBEZOO_HOME% (config, реестр ошибок),\n"
                   "сторонние записи MCP и сторонние кастомные режимы. Резервная "
                   "копия .bak\nсоздаётся перед изменением каждого файла.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Использование: vibezoo doctor [flags]",
        /* summary */ "Проверка состояния без изменений: выполняет 9 проверок и "
                      "сообщает\nhealthy|degraded|critical. Ничего не записывает на диск.",
        /* rows_label */ "Флаги",
        /* rows */ kDoctorFlagsRu,
        /* row_count */ std::size(kDoctorFlagsRu),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Использование: vibezoo list-tools [flags]",
        /* summary */ "Вывести список 6 инструментов vz_* MCP с действиями, статусом и описанием.",
        /* rows_label */ "Флаги",
        /* rows */ kListToolsFlagsRu,
        /* row_count */ std::size(kListToolsFlagsRu),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Использование: vibezoo config default|validate",
        /* summary */ "Показать активную конфигурацию и проверить "
                      "%VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Подкоманды",
        /* rows */ kConfigSubcommandsRu,
        /* row_count */ std::size(kConfigSubcommandsRu),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Использование: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Управление локальным реестром ошибок. mark-auto-fix записывает, "
                      "успешна\nли попытка автоматического исправления для записи.",
        /* rows_label */ "Флаги (mark-auto-fix)",
        /* rows */ kErrorFlagsRu,
        /* row_count */ std::size(kErrorFlagsRu),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Использование: vibezoo --version [--json]",
        /* summary */ "Вывести версию VibeZoo. --json выводит "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Флаги",
        /* rows */ kVersionFlagsRu,
        /* row_count */ std::size(kVersionFlagsRu),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogRu = {
    /* tag */ "ru",
    /* labels */ &kLabelsRu,
    /* pages */ kPagesRu,
    /* page_count */ std::size(kPagesRu),
    /* commands */ kCommandsRu,
    /* command_count */ std::size(kCommandsRu),
};

}  // namespace vibezoo::i18n::locales
