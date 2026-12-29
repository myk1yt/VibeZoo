// VibeZoo native -- Korean help catalog.
// Mirrors en.hpp field-for-field: every page carries its own usage/summary/
// rows/example and every flag array has the same row count as English.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsKo = {
    /* tagline */ " — Zoo Code용 네이티브 MCP 서버 및 툴킷",
    /* usage */ "사용법: vibezoo <command> [flags]",
    /* label_commands */ "명령",
    /* label_flags */ "플래그",
    /* label_subcommands */ "하위 명령",
    /* label_mark_auto_fix_flags */ "플래그 (mark-auto-fix)",
    /* label_example */ "예시",
    /* footer */ "명령별 플래그는 \"vibezoo <command> --help\"로 확인하세요.",
    /* docs */ "문서: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsKo[] = {
    {"serve-stdio", "MCP stdio 서버 실행 (Zoo Code가 연결하는 통로)"},
    {"install", "바이너리, Zoo Code MCP 항목, 커스텀 모드 설치 또는 업그레이드"},
    {"uninstall", "vibezoo MCP 항목과 VibeZoo 커스텀 모드 제거"},
    {"doctor", "읽기 전용 상태 점검 (검사 9개, --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "6개 vz_* MCP 도구 목록 (--json)"},
    {"config default", "내장 기본 config.json 출력"},
    {"config validate", "%VIBEZOO_HOME%\\config.json 검증"},
    {"error", "로컬 오류 레지스트리 관리 (mark-auto-fix)"},
    {"--version", "버전 출력 (--json으로 기계 판독 형식)"},
};

inline constexpr HelpRowL kInstallFlagsKo[] = {
    {"--tools <target>",
     "대상: all|zoo-code|antigravity|claude-code|cursor|cline (기본값: all)"},
    {"--workspace <dir>",
     "설치 요약에 보고할 워크스페이스 루트 (파일 쓰기 없음)"},
    {"--clean-project <dir>", "<dir>\\.roo\\mcp.json에서 vibezoo 항목 제거"},
    {"--bin-dir <dir>",
     "vibezoo.exe를 설치할 디렉터리 지정"},
    {"--zoo-settings <path>",
     "Zoo Code mcp_settings.json 경로 지정 (파일 또는 디렉터리)"},
    {"--no-modes", "custom_modes.yaml 건너뛰기 (VibeZoo 커스텀 모드)"},
    {"--dry-run", "파일을 쓰지 않고 실행 계획만 보고"},
    {"--force", "바이너리가 최신이어도 강제 재설치"},
    {"--json", "기계 판독용 JSON 보고서 출력"},
    {"-h, --help", "이 도움말 표시"},
};

inline constexpr HelpRowL kUninstallFlagsKo[] = {
    {"--tools <target>",
     "대상: all|zoo-code|antigravity|claude-code|cursor|cline (필수)"},
    {"--zoo-settings <path>",
     "Zoo Code mcp_settings.json 경로 지정 (파일 또는 디렉터리)"},
    {"--json", "기계 판독용 JSON 보고서 출력"},
    {"-h, --help", "이 도움말 표시"},
};

inline constexpr HelpRowL kDoctorFlagsKo[] = {
    {"--json", "기계 판독용 JSON 보고서 출력"},
    {"--workspace <dir>",
     "검사할 워크스페이스 디렉터리 (기본값: 현재 디렉터리)"},
    {"--zoo-settings <path>",
     "Zoo Code mcp_settings.json 경로 지정 (파일 또는 디렉터리)"},
    {"-h, --help", "이 도움말 표시"},
};

inline constexpr HelpRowL kListToolsFlagsKo[] = {
    {"--json", "기계 판독용 JSON 목록 출력"},
    {"-h, --help", "이 도움말 표시"},
};

inline constexpr HelpRowL kConfigSubcommandsKo[] = {
    {"default", "내장 기본 config.json 출력"},
    {"validate", "%VIBEZOO_HOME%\\config.json 검증 후 {valid, errors} 출력"},
    {"-h, --help", "이 도움말 표시"},
};

inline constexpr HelpRowL kErrorFlagsKo[] = {
    {"--entry-id <id>", "오류 레지스트리 항목 id"},
    {"--success <true|false>", "자동 수정 시도 성공 여부"},
    {"-h, --help", "이 도움말 표시"},
};

inline constexpr HelpRowL kVersionFlagsKo[] = {
    {"--json", "기계 판독용 JSON 객체 출력"},
    {"-h, --help", "이 도움말 표시"},
};

inline constexpr HelpPageL kPagesKo[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "사용법: vibezoo serve-stdio",
        /* summary */ "MCP stdio 서버를 실행합니다. stdin에서 줄 단위 JSON-RPC 2.0(NDJSON)\n"
                      "요청을 읽고 stdout으로 응답을 쓰며, stderr 출력은 0바이트이고\n"
                      "stdin EOF에서 exit 0으로 종료합니다.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "사용법: vibezoo install [플래그]",
        /* summary */ "선택한 도구에 vibezoo 바이너리, Zoo Code MCP 항목, VibeZoo 커스텀 모드를\n"
                      "설치하거나 업그레이드합니다.",
        /* rows_label */ "플래그",
        /* rows */ kInstallFlagsKo,
        /* row_count */ std::size(kInstallFlagsKo),
        /* note */ "이 명령은 사용자 데이터를 절대 삭제하지 않으며, 파일을 바꾸기 전에 항상\n"
                   ".bak 백업을 만듭니다.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "사용법: vibezoo uninstall --tools zoo-code [플래그]",
        /* summary */ "mcp_settings.json에서 vibezoo MCP 항목을, custom_modes.yaml에서 VibeZoo\n"
                      "커스텀 모드 블록을 제거합니다.",
        /* rows_label */ "플래그",
        /* rows */ kUninstallFlagsKo,
        /* row_count */ std::size(kUninstallFlagsKo),
        /* note */ "제거 대상: vibezoo MCP 항목과 VibeZoo 커스텀 모드.\n"
                   "유지 대상: vibezoo.exe, %VIBEZOO_HOME%(설정, 오류 레지스트리), 다른 MCP 항목과\n"
                   "다른 커스텀 모드. 수정되는 모든 파일에는 .bak 백업이 먼저 기록됩니다.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "사용법: vibezoo doctor [플래그]",
        /* summary */ "읽기 전용 상태 점검: 검사 9개를 실행하고 healthy|degraded|critical을\n"
                      "보고합니다. 디스크에 아무것도 쓰지 않습니다.",
        /* rows_label */ "플래그",
        /* rows */ kDoctorFlagsKo,
        /* row_count */ std::size(kDoctorFlagsKo),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "사용법: vibezoo list-tools [플래그]",
        /* summary */ "6개 vz_* MCP 도구의 작업, 상태, 요약을 나열합니다.",
        /* rows_label */ "플래그",
        /* rows */ kListToolsFlagsKo,
        /* row_count */ std::size(kListToolsFlagsKo),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "사용법: vibezoo config default|validate",
        /* summary */ "활성 구성을 확인하고 %VIBEZOO_HOME%\\config.json을\n검증합니다.",
        /* rows_label */ "하위 명령",
        /* rows */ kConfigSubcommandsKo,
        /* row_count */ std::size(kConfigSubcommandsKo),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "사용법: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "로컬 오류 레지스트리를 관리합니다. mark-auto-fix는 오류 항목에 대한\n"
                      "자동 수정 시도 성공 여부를 기록합니다.",
        /* rows_label */ "플래그 (mark-auto-fix)",
        /* rows */ kErrorFlagsKo,
        /* row_count */ std::size(kErrorFlagsKo),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "사용법: vibezoo --version [--json]",
        /* summary */ "VibeZoo 버전을 출력합니다. --json은 "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}를 출력합니다.",
        /* rows_label */ "플래그",
        /* rows */ kVersionFlagsKo,
        /* row_count */ std::size(kVersionFlagsKo),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogKo = {
    /* tag */ "ko",
    /* labels */ &kLabelsKo,
    /* pages */ kPagesKo,
    /* page_count */ std::size(kPagesKo),
    /* commands */ kCommandsKo,
    /* command_count */ std::size(kCommandsKo),
};

}  // namespace vibezoo::i18n::locales
