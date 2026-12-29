// VibeZoo native -- Spanish help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsEs = {
    /* tagline */ " — servidor MCP nativo y toolkit para Zoo Code",
    /* usage */ "Uso: vibezoo <command> [flags]",
    /* label_commands */ "Comandos",
    /* label_flags */ "Opciones",
    /* label_subcommands */ "Subcomandos",
    /* label_mark_auto_fix_flags */ "Opciones (mark-auto-fix)",
    /* label_example */ "Ejemplo",
    /* footer */ "Ejecuta \"vibezoo <command> --help\" para ver las opciones de cada comando.",
    /* docs */ "Documentación: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsEs[] = {
    {"serve-stdio", "Ejecuta el servidor MCP stdio (Zoo Code se conecta aquí)"},
    {"install", "Instala o actualiza el binario, la entrada MCP de Zoo Code y los modos personalizados"},
    {"uninstall", "Elimina la entrada MCP de vibezoo y los modos personalizados de VibeZoo"},
    {"doctor", "Comprobación de salud de solo lectura (9 comprobaciones; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Lista las 6 herramientas MCP vz_* (--json)"},
    {"config default", "Imprime el config.json predeterminado integrado"},
    {"config validate", "Valida %VIBEZOO_HOME%\\config.json"},
    {"error", "Gestiona el registro local de errores (mark-auto-fix)"},
    {"--version", "Imprime la versión (--json para formato legible por máquina)"},
};

inline constexpr HelpRowL kInstallFlagsEs[] = {
    {"--tools <target>",
     "Destino(s): all|zoo-code|antigravity|claude-code|cursor|cline (predeterminado: all)"},
    {"--workspace <dir>",
     "Raíz del workspace indicada en el resumen de instalación (sin escrituras)"},
    {"--clean-project <dir>", "Elimina la entrada vibezoo de <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Sobrescribe el directorio que recibe vibezoo.exe"},
    {"--zoo-settings <path>",
     "Ruta explícita al mcp_settings.json de Zoo Code (o su directorio)"},
    {"--no-modes", "Omite custom_modes.yaml (modos personalizados de VibeZoo)"},
    {"--dry-run", "Muestra el plan sin escribir ningún archivo"},
    {"--force", "Reinstala aunque el binario ya esté actualizado"},
    {"--json", "Imprime el informe JSON legible por máquina"},
    {"-h, --help", "Muestra esta ayuda"},
};

inline constexpr HelpRowL kUninstallFlagsEs[] = {
    {"--tools <target>",
     "Destino(s): all|zoo-code|antigravity|claude-code|cursor|cline (obligatorio)"},
    {"--zoo-settings <path>",
     "Ruta explícita al mcp_settings.json de Zoo Code (o su directorio)"},
    {"--json", "Imprime el informe JSON legible por máquina"},
    {"-h, --help", "Muestra esta ayuda"},
};

inline constexpr HelpRowL kDoctorFlagsEs[] = {
    {"--json", "Imprime el informe JSON legible por máquina"},
    {"--workspace <dir>",
     "Directorio del workspace a inspeccionar (predeterminado: directorio actual)"},
    {"--zoo-settings <path>",
     "Ruta explícita al mcp_settings.json de Zoo Code (o su directorio)"},
    {"-h, --help", "Muestra esta ayuda"},
};

inline constexpr HelpRowL kListToolsFlagsEs[] = {
    {"--json", "Imprime la lista JSON legible por máquina"},
    {"-h, --help", "Muestra esta ayuda"},
};

inline constexpr HelpRowL kConfigSubcommandsEs[] = {
    {"default", "Imprime el config.json predeterminado integrado"},
    {"validate", "Valida %VIBEZOO_HOME%\\config.json e imprime {valid, errors}"},
    {"-h, --help", "Muestra esta ayuda"},
};

inline constexpr HelpRowL kErrorFlagsEs[] = {
    {"--entry-id <id>", "Id de la entrada del registro de errores"},
    {"--success <true|false>", "Si el intento de corrección automática tuvo éxito"},
    {"-h, --help", "Muestra esta ayuda"},
};

inline constexpr HelpRowL kVersionFlagsEs[] = {
    {"--json", "Imprime el objeto JSON legible por máquina"},
    {"-h, --help", "Muestra esta ayuda"},
};

inline constexpr HelpPageL kPagesEs[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Uso: vibezoo serve-stdio",
        /* summary */ "Ejecuta el servidor MCP stdio. Lee solicitudes JSON-RPC 2.0 delimitadas por\n"
                      "saltos de línea (NDJSON) desde stdin, escribe respuestas en stdout, produce\n"
                      "0 bytes en stderr y termina con código 0 al recibir EOF en stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Uso: vibezoo install [flags]",
        /* summary */ "Instala o actualiza el binario vibezoo, la entrada MCP de Zoo Code y los\n"
                      "modos personalizados de VibeZoo para las herramientas seleccionadas.",
        /* rows_label */ "Opciones",
        /* rows */ kInstallFlagsEs,
        /* row_count */ std::size(kInstallFlagsEs),
        /* note */ "Este comando NUNCA elimina datos del usuario y siempre escribe copias .bak\n"
                   "antes de modificar archivos.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Uso: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Elimina la entrada MCP de vibezoo de mcp_settings.json y los bloques de\n"
                      "modos personalizados de VibeZoo de custom_modes.yaml.",
        /* rows_label */ "Opciones",
        /* rows */ kUninstallFlagsEs,
        /* row_count */ std::size(kUninstallFlagsEs),
        /* note */ "Elimina: la entrada MCP de vibezoo y los modos personalizados de VibeZoo.\n"
                   "Conserva: vibezoo.exe, %VIBEZOO_HOME% (config, registro de errores), entradas\n"
                   "MCP ajenas y modos personalizados ajenos. Se escribe una copia .bak antes de\n"
                   "cada archivo modificado.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Uso: vibezoo doctor [flags]",
        /* summary */ "Comprobación de salud de solo lectura: ejecuta 9 comprobaciones e informa\n"
                      "healthy|degraded|critical. Nunca escribe en disco.",
        /* rows_label */ "Opciones",
        /* rows */ kDoctorFlagsEs,
        /* row_count */ std::size(kDoctorFlagsEs),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Uso: vibezoo list-tools [flags]",
        /* summary */ "Lista las 6 herramientas MCP vz_* con sus acciones, estado y resumen.",
        /* rows_label */ "Opciones",
        /* rows */ kListToolsFlagsEs,
        /* row_count */ std::size(kListToolsFlagsEs),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Uso: vibezoo config default|validate",
        /* summary */ "Inspecciona la configuración activa y valida %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Subcomandos",
        /* rows */ kConfigSubcommandsEs,
        /* row_count */ std::size(kConfigSubcommandsEs),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Uso: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Gestiona el registro local de errores. mark-auto-fix registra si un intento\n"
                      "de corrección automática para una entrada tuvo éxito.",
        /* rows_label */ "Opciones (mark-auto-fix)",
        /* rows */ kErrorFlagsEs,
        /* row_count */ std::size(kErrorFlagsEs),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Uso: vibezoo --version [--json]",
        /* summary */ "Imprime la versión de VibeZoo. --json imprime "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Opciones",
        /* rows */ kVersionFlagsEs,
        /* row_count */ std::size(kVersionFlagsEs),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogEs = {
    /* tag */ "es",
    /* labels */ &kLabelsEs,
    /* pages */ kPagesEs,
    /* page_count */ std::size(kPagesEs),
    /* commands */ kCommandsEs,
    /* command_count */ std::size(kCommandsEs),
};

}  // namespace vibezoo::i18n::locales
