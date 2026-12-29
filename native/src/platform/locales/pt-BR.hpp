// VibeZoo native -- Brazilian Portuguese help catalog. Mirrors en.hpp; empty
// fields fall back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsPtBR = {
    /* tagline */ " — servidor MCP nativo e toolkit para o Zoo Code",
    /* usage */ "Uso: vibezoo <command> [flags]",
    /* label_commands */ "Comandos",
    /* label_flags */ "Opções",
    /* label_subcommands */ "Subcomandos",
    /* label_mark_auto_fix_flags */ "Opções (mark-auto-fix)",
    /* label_example */ "Exemplo",
    /* footer */ "Execute \"vibezoo <command> --help\" para ver as opções de cada comando.",
    /* docs */ "Documentação: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsPtBR[] = {
    {"serve-stdio", "Executa o servidor MCP stdio (o Zoo Code se conecta aqui)"},
    {"install", "Instala ou atualiza o binário, a entrada MCP do Zoo Code e os modos personalizados"},
    {"uninstall", "Remove a entrada MCP do vibezoo e os modos personalizados do VibeZoo"},
    {"doctor", "Verificação de integridade somente leitura (9 verificações; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Lista as 6 ferramentas MCP vz_* (--json)"},
    {"config default", "Imprime o config.json padrão embutido"},
    {"config validate", "Valida %VIBEZOO_HOME%\\config.json"},
    {"error", "Gerencia o registro local de erros (mark-auto-fix)"},
    {"--version", "Imprime a versão (--json para formato legível por máquina)"},
};

inline constexpr HelpRowL kInstallFlagsPtBR[] = {
    {"--tools <target>",
     "Destino(s): all|zoo-code|antigravity|claude-code|cursor|cline (padrão: all)"},
    {"--workspace <dir>",
     "Raiz do workspace informada no resumo da instalação (sem gravações)"},
    {"--clean-project <dir>", "Remove a entrada vibezoo de <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Substitui o diretório que recebe o vibezoo.exe"},
    {"--zoo-settings <path>",
     "Caminho explícito do mcp_settings.json do Zoo Code (ou seu diretório)"},
    {"--no-modes", "Pula o custom_modes.yaml (modos personalizados do VibeZoo)"},
    {"--dry-run", "Mostra o plano sem gravar nenhum arquivo"},
    {"--force", "Reinstala mesmo que o binário já esteja atualizado"},
    {"--json", "Imprime o relatório JSON legível por máquina"},
    {"-h, --help", "Mostra esta ajuda"},
};

inline constexpr HelpRowL kUninstallFlagsPtBR[] = {
    {"--tools <target>",
     "Destino(s): all|zoo-code|antigravity|claude-code|cursor|cline (obrigatório)"},
    {"--zoo-settings <path>",
     "Caminho explícito do mcp_settings.json do Zoo Code (ou seu diretório)"},
    {"--json", "Imprime o relatório JSON legível por máquina"},
    {"-h, --help", "Mostra esta ajuda"},
};

inline constexpr HelpRowL kDoctorFlagsPtBR[] = {
    {"--json", "Imprime o relatório JSON legível por máquina"},
    {"--workspace <dir>",
     "Diretório do workspace a inspecionar (padrão: diretório atual)"},
    {"--zoo-settings <path>",
     "Caminho explícito do mcp_settings.json do Zoo Code (ou seu diretório)"},
    {"-h, --help", "Mostra esta ajuda"},
};

inline constexpr HelpRowL kListToolsFlagsPtBR[] = {
    {"--json", "Imprime a lista JSON legível por máquina"},
    {"-h, --help", "Mostra esta ajuda"},
};

inline constexpr HelpRowL kConfigSubcommandsPtBR[] = {
    {"default", "Imprime o config.json padrão embutido"},
    {"validate", "Valida %VIBEZOO_HOME%\\config.json e imprime {valid, errors}"},
    {"-h, --help", "Mostra esta ajuda"},
};

inline constexpr HelpRowL kErrorFlagsPtBR[] = {
    {"--entry-id <id>", "Id da entrada no registro de erros"},
    {"--success <true|false>", "Se a tentativa de correção automática foi bem-sucedida"},
    {"-h, --help", "Mostra esta ajuda"},
};

inline constexpr HelpRowL kVersionFlagsPtBR[] = {
    {"--json", "Imprime o objeto JSON legível por máquina"},
    {"-h, --help", "Mostra esta ajuda"},
};

inline constexpr HelpPageL kPagesPtBR[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Uso: vibezoo serve-stdio",
        /* summary */ "Executa o servidor MCP stdio. Lê requisições JSON-RPC 2.0 delimitadas por\n"
                      "quebras de linha (NDJSON) da stdin, escreve respostas na stdout, produz\n"
                      "0 bytes na stderr e encerra com código 0 no EOF da stdin.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Uso: vibezoo install [flags]",
        /* summary */ "Instala ou atualiza o binário vibezoo, a entrada MCP do Zoo Code e os\n"
                      "modos personalizados do VibeZoo para as ferramentas selecionadas.",
        /* rows_label */ "Opções",
        /* rows */ kInstallFlagsPtBR,
        /* row_count */ std::size(kInstallFlagsPtBR),
        /* note */ "Este comando NUNCA exclui dados do usuário e sempre grava backups .bak\n"
                   "antes de alterar arquivos.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Uso: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Remove a entrada MCP do vibezoo do mcp_settings.json e os blocos de modos\n"
                      "personalizados do VibeZoo do custom_modes.yaml.",
        /* rows_label */ "Opções",
        /* rows */ kUninstallFlagsPtBR,
        /* row_count */ std::size(kUninstallFlagsPtBR),
        /* note */ "Remove: a entrada MCP do vibezoo e os modos personalizados do VibeZoo.\n"
                   "Mantém: vibezoo.exe, %VIBEZOO_HOME% (config, registro de erros), entradas\n"
                   "MCP de terceiros e modos personalizados de terceiros. Um backup .bak é\n"
                   "gravado antes de cada arquivo modificado.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Uso: vibezoo doctor [flags]",
        /* summary */ "Verificação de integridade somente leitura: executa 9 verificações e reporta\n"
                      "healthy|degraded|critical. Nunca grava em disco.",
        /* rows_label */ "Opções",
        /* rows */ kDoctorFlagsPtBR,
        /* row_count */ std::size(kDoctorFlagsPtBR),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Uso: vibezoo list-tools [flags]",
        /* summary */ "Lista as 6 ferramentas MCP vz_* com suas ações, status e resumo.",
        /* rows_label */ "Opções",
        /* rows */ kListToolsFlagsPtBR,
        /* row_count */ std::size(kListToolsFlagsPtBR),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Uso: vibezoo config default|validate",
        /* summary */ "Inspeciona a configuração ativa e valida %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Subcomandos",
        /* rows */ kConfigSubcommandsPtBR,
        /* row_count */ std::size(kConfigSubcommandsPtBR),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Uso: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Gerencia o registro local de erros. mark-auto-fix registra se uma tentativa\n"
                      "de correção automática para uma entrada foi bem-sucedida.",
        /* rows_label */ "Opções (mark-auto-fix)",
        /* rows */ kErrorFlagsPtBR,
        /* row_count */ std::size(kErrorFlagsPtBR),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Uso: vibezoo --version [--json]",
        /* summary */ "Imprime a versão do VibeZoo. --json imprime "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Opções",
        /* rows */ kVersionFlagsPtBR,
        /* row_count */ std::size(kVersionFlagsPtBR),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogPtBR = {
    /* tag */ "pt-BR",
    /* labels */ &kLabelsPtBR,
    /* pages */ kPagesPtBR,
    /* page_count */ std::size(kPagesPtBR),
    /* commands */ kCommandsPtBR,
    /* command_count */ std::size(kCommandsPtBR),
};

}  // namespace vibezoo::i18n::locales
