// VibeZoo native -- minimal locale catalog (EN + KO compiled in).
#include "i18n.hpp"

#include <array>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>

#include "version.hpp"

namespace vibezoo::i18n {

namespace {

struct CatalogEntry {
    std::string_view en;
    std::string_view ko;
};

// Indexed by the Msg enum.
constexpr std::array<CatalogEntry, 2> kCatalog = {{
    {
        "usage: vibezoo [--version [--json]] | serve-stdio | install | uninstall --tools zoo-code [--zoo-settings <path>] [--json] | doctor | config default|validate | list-tools | error",
        "사용법: vibezoo [--version [--json]] | serve-stdio | install | uninstall --tools zoo-code [--zoo-settings <경로>] [--json] | doctor | config default|validate | list-tools | error",
    },
    {
        "is not yet implemented in this build",
        "은(는) 아직 이 빌드에서 구현되지 않았습니다",
    },
}};

// ---------------------------------------------------------------------------
// help_* catalog family: bilingual fragments rendered into the CLI help
// screens. Korean is provided for the top-level screen and the core commands
// (install, uninstall, doctor); secondary commands leave .ko empty and reuse
// the English text.
// ---------------------------------------------------------------------------
struct BiText {
    std::string_view en;
    std::string_view ko;
};

struct HelpRow {
    std::string_view key;  // command, flag or subcommand token
    BiText desc;
};

struct HelpPage {
    std::string_view command;
    BiText usage;
    BiText summary;
    const BiText* rows_label;  // nullptr when rows is nullptr
    const HelpRow* rows;
    std::size_t row_count;
    BiText note;     // empty .en => omitted
    BiText example;  // empty .en => omitted
};

std::string_view pick(const BiText& text) {
    return (is_korean() && !text.ko.empty()) ? text.ko : text.en;
}

// Shared labels and top-level help fragments (help_usage etc.).
constexpr BiText kHelpTagline = {
    " — native MCP server & toolkit for Zoo Code",
    " — Zoo Code용 네이티브 MCP 서버 및 툴킷",
};
constexpr BiText kHelpUsage = {
    "Usage: vibezoo <command> [flags]",
    "사용법: vibezoo <command> [flags]",
};
constexpr BiText kHelpLabelCommands = {"Commands", "명령"};
constexpr BiText kHelpLabelFlags = {"Flags", "플래그"};
constexpr BiText kHelpLabelSubcommands = {"Subcommands", "하위 명령"};
constexpr BiText kHelpLabelMarkAutoFixFlags = {"Flags (mark-auto-fix)", ""};
constexpr BiText kHelpLabelExample = {"Example", "예시"};
constexpr BiText kHelpFooter = {
    "Run \"vibezoo <command> --help\" for command-specific flags.",
    "명령별 플래그는 \"vibezoo <command> --help\"로 확인하세요.",
};
constexpr BiText kHelpDocs = {
    "Docs: https://github.com/myk1yt/VibeZoo",
    "문서: https://github.com/myk1yt/VibeZoo",
};

// help_command: one-line descriptions of every top-level command.
constexpr HelpRow kHelpCommands[] = {
    {"serve-stdio",
     {"Run the MCP stdio server (Zoo Code connects here)",
      "MCP stdio 서버 실행 (Zoo Code가 연결하는 통로)"}},
    {"install",
     {"Install or upgrade the binary, Zoo Code MCP entry, custom modes",
      "바이너리, Zoo Code MCP 항목, 커스텀 모드 설치 또는 업그레이드"}},
    {"uninstall",
     {"Remove the vibezoo MCP entry and VibeZoo custom modes",
      "vibezoo MCP 항목과 VibeZoo 커스텀 모드 제거"}},
    {"doctor",
     {"Read-only health check (8 checks; --json, --workspace <dir>)",
      "읽기 전용 상태 점검 (검사 8개, --json, --workspace <dir>)"}},
    {"list-tools",
     {"List the 6 vz_* MCP tools (--json)", "6개 vz_* MCP 도구 목록 (--json)"}},
    {"config default",
     {"Print the built-in default config.json", "내장 기본 config.json 출력"}},
    {"config validate",
     {"Validate %VIBEZOO_HOME%\\config.json", "%VIBEZOO_HOME%\\config.json 검증"}},
    {"error",
     {"Manage the local error registry (mark-auto-fix)",
      "로컬 오류 레지스트리 관리 (mark-auto-fix)"}},
    {"--version",
     {"Print version (--json for machine-readable)",
      "버전 출력 (--json으로 기계 판독 형식)"}},
};

// help_install_*: `vibezoo install` flags.
constexpr HelpRow kHelpInstallFlags[] = {
    {"--tools <target>",
     {"Target(s): all|zoo-code|antigravity|claude-code|cursor|cline (default: all)",
      "대상: all|zoo-code|antigravity|claude-code|cursor|cline (기본값: all)"}},
    {"--workspace <dir>",
     {"Workspace root reported in the install summary (no writes)",
      "설치 요약에 보고할 워크스페이스 루트 (파일 쓰기 없음)"}},
    {"--clean-project <dir>",
     {"Remove the vibezoo entry from <dir>\\.roo\\mcp.json",
      "<dir>\\.roo\\mcp.json에서 vibezoo 항목 제거"}},
    {"--bin-dir <dir>",
     {"Override the directory that receives vibezoo.exe",
      "vibezoo.exe를 설치할 디렉터리 지정"}},
    {"--zoo-settings <path>",
     {"Explicit Zoo Code mcp_settings.json path (or its directory)",
      "Zoo Code mcp_settings.json 경로 지정 (파일 또는 디렉터리)"}},
    {"--no-modes",
     {"Skip custom_modes.yaml (VibeZoo custom modes)",
      "custom_modes.yaml 건너뛰기 (VibeZoo 커스텀 모드)"}},
    {"--dry-run",
     {"Report the plan without writing any files",
      "파일을 쓰지 않고 실행 계획만 보고"}},
    {"--force",
     {"Reinstall even when the binary is already up to date",
      "바이너리가 최신이어도 강제 재설치"}},
    {"--json",
     {"Print the machine-readable JSON report", "기계 판독용 JSON 보고서 출력"}},
    {"-h, --help", {"Show this help", "이 도움말 표시"}},
};

constexpr HelpRow kHelpUninstallFlags[] = {
    {"--tools <target>", {"Must be zoo-code (required)", "zoo-code 필수"}},
    {"--zoo-settings <path>",
     {"Explicit Zoo Code mcp_settings.json path (or its directory)",
      "Zoo Code mcp_settings.json 경로 지정 (파일 또는 디렉터리)"}},
    {"--json",
     {"Print the machine-readable JSON report", "기계 판독용 JSON 보고서 출력"}},
    {"-h, --help", {"Show this help", "이 도움말 표시"}},
};

constexpr HelpRow kHelpDoctorFlags[] = {
    {"--json",
     {"Print the machine-readable JSON report", "기계 판독용 JSON 보고서 출력"}},
    {"--workspace <dir>",
     {"Workspace directory to inspect (default: current directory)",
      "검사할 워크스페이스 디렉터리 (기본값: 현재 디렉터리)"}},
    {"-h, --help", {"Show this help", "이 도움말 표시"}},
};

// Secondary commands: .ko is empty so Korean reuses the English text.
constexpr HelpRow kHelpListToolsFlags[] = {
    {"--json", {"Print the machine-readable JSON list", ""}},
    {"-h, --help", {"Show this help", ""}},
};

constexpr HelpRow kHelpConfigSubcommands[] = {
    {"default", {"Print the built-in default config.json", ""}},
    {"validate", {"Validate %VIBEZOO_HOME%\\config.json and print {valid, errors}", ""}},
    {"-h, --help", {"Show this help", ""}},
};

constexpr HelpRow kHelpErrorFlags[] = {
    {"--entry-id <id>", {"Error registry entry id", ""}},
    {"--success <true|false>", {"Whether the auto-fix attempt succeeded", ""}},
    {"-h, --help", {"Show this help", ""}},
};

constexpr HelpRow kHelpVersionFlags[] = {
    {"--json", {"Print the machine-readable JSON object", ""}},
    {"-h, --help", {"Show this help", ""}},
};

constexpr HelpPage kHelpPages[] = {
    {"serve-stdio",
     {"Usage: vibezoo serve-stdio", ""},
     {"Run the MCP stdio server. Reads newline-delimited JSON-RPC 2.0 (NDJSON)\n"
      "requests from stdin, writes responses to stdout, produces 0 stderr bytes,\n"
      "and exits 0 on stdin EOF.",
      ""},
     nullptr,
     nullptr,
     0,
     {"", ""},
     {"", ""}},
    {"install",
     {"Usage: vibezoo install [flags]", "사용법: vibezoo install [플래그]"},
     {"Install or upgrade the vibezoo binary, the Zoo Code MCP entry and the\n"
      "VibeZoo custom modes for the selected tools.",
      "선택한 도구에 vibezoo 바이너리, Zoo Code MCP 항목, VibeZoo 커스텀 모드를\n"
      "설치하거나 업그레이드합니다."},
     &kHelpLabelFlags,
     kHelpInstallFlags,
     std::size(kHelpInstallFlags),
     {"This command NEVER deletes user data and always writes .bak backups before\n"
      "changing files.",
      "이 명령은 사용자 데이터를 절대 삭제하지 않으며, 파일을 바꾸기 전에 항상\n"
      ".bak 백업을 만듭니다."},
     {"vibezoo install --tools zoo-code --zoo-settings "
      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization.zoo-code\\settings\\mcp_settings.json\" "
      "--json",
      ""}},
    {"uninstall",
     {"Usage: vibezoo uninstall --tools zoo-code [flags]",
      "사용법: vibezoo uninstall --tools zoo-code [플래그]"},
     {"Remove the vibezoo MCP entry from mcp_settings.json and the VibeZoo custom\n"
      "mode blocks from custom_modes.yaml.",
      "mcp_settings.json에서 vibezoo MCP 항목을, custom_modes.yaml에서 VibeZoo\n"
      "커스텀 모드 블록을 제거합니다."},
     &kHelpLabelFlags,
     kHelpUninstallFlags,
     std::size(kHelpUninstallFlags),
     {"Removes: the vibezoo MCP entry and VibeZoo custom modes.\n"
      "Leaves: vibezoo.exe, %VIBEZOO_HOME% (config, error registry), foreign MCP\n"
      "entries and foreign custom modes. A .bak backup is written before every\n"
      "modified file.",
      "제거 대상: vibezoo MCP 항목과 VibeZoo 커스텀 모드.\n"
      "유지 대상: vibezoo.exe, %VIBEZOO_HOME%(설정, 오류 레지스트리), 다른 MCP 항목과\n"
      "다른 커스텀 모드. 수정되는 모든 파일에는 .bak 백업이 먼저 기록됩니다."},
     {"vibezoo uninstall --tools zoo-code --json", ""}},
    {"doctor",
     {"Usage: vibezoo doctor [flags]", "사용법: vibezoo doctor [플래그]"},
     {"Read-only health check: runs 8 checks and reports healthy|degraded|critical.\n"
      "Never writes to disk.",
      "읽기 전용 상태 점검: 검사 8개를 실행하고 healthy|degraded|critical을\n"
      "보고합니다. 디스크에 아무것도 쓰지 않습니다."},
     &kHelpLabelFlags,
     kHelpDoctorFlags,
     std::size(kHelpDoctorFlags),
     {"", ""},
     {"vibezoo doctor --workspace . --json", ""}},
    {"list-tools",
     {"Usage: vibezoo list-tools [flags]", ""},
     {"List the 6 vz_* MCP tools with their actions, status and summary.", ""},
     &kHelpLabelFlags,
     kHelpListToolsFlags,
     std::size(kHelpListToolsFlags),
     {"", ""},
     {"vibezoo list-tools --json", ""}},
    {"config",
     {"Usage: vibezoo config default|validate", ""},
     {"Inspect the active configuration and validate %VIBEZOO_HOME%\\config.json.",
      ""},
     &kHelpLabelSubcommands,
     kHelpConfigSubcommands,
     std::size(kHelpConfigSubcommands),
     {"", ""},
     {"vibezoo config validate", ""}},
    {"error",
     {"Usage: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
      ""},
     {"Manage the local error registry. mark-auto-fix records whether an auto-fix\n"
      "attempt for an entry succeeded.",
      ""},
     &kHelpLabelMarkAutoFixFlags,
     kHelpErrorFlags,
     std::size(kHelpErrorFlags),
     {"", ""},
     {"vibezoo error mark-auto-fix --entry-id 3f2a9c --success true", ""}},
    {"--version",
     {"Usage: vibezoo --version [--json]", ""},
     {"Print the VibeZoo version. --json prints "
      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
      ""},
     &kHelpLabelFlags,
     kHelpVersionFlags,
     std::size(kHelpVersionFlags),
     {"", ""},
     {"vibezoo --version --json", ""}},
};

std::string render_rows(const HelpRow* rows, std::size_t count) {
    std::size_t width = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (rows[i].key.size() > width) width = rows[i].key.size();
    }
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        out += "  ";
        out += rows[i].key;
        out.append(width - rows[i].key.size() + 2, ' ');
        out += pick(rows[i].desc);
        out += '\n';
    }
    return out;
}

std::string render_main_help() {
    std::string out;
    out += "vibezoo ";
    out += VIBEZOO_VERSION;
    out += pick(kHelpTagline);
    out += "\n\n";
    out += pick(kHelpUsage);
    out += "\n\n";
    out += pick(kHelpLabelCommands);
    out += ":\n";
    out += render_rows(kHelpCommands, std::size(kHelpCommands));
    out += "\n";
    out += pick(kHelpFooter);
    out += "\n";
    out += pick(kHelpDocs);
    out += "\n";
    return out;
}

std::string render_page(const HelpPage& page) {
    std::string out;
    out += pick(page.usage);
    out += "\n\n";
    out += pick(page.summary);
    out += "\n";
    if (page.rows != nullptr && page.rows_label != nullptr && page.row_count > 0) {
        out += "\n";
        out += pick(*page.rows_label);
        out += ":\n";
        out += render_rows(page.rows, page.row_count);
    }
    if (!page.note.en.empty()) {
        out += "\n";
        out += pick(page.note);
        out += "\n";
    }
    if (!page.example.en.empty()) {
        out += "\n";
        out += pick(kHelpLabelExample);
        out += ":\n  ";
        out += pick(page.example);
        out += "\n";
    }
    return out;
}

std::string_view env_lang() {
    const char* v = std::getenv("VIBEZOO_LANG");
    return v == nullptr ? std::string_view{} : std::string_view{v};
}

}  // namespace

bool is_korean() {
    const std::string_view lang = env_lang();
    return lang.substr(0, 2) == "ko" || lang.substr(0, 2) == "KO";
}

std::string_view language_tag() { return is_korean() ? "ko" : "en"; }

std::string_view tr(Msg id) {
    const CatalogEntry& e = kCatalog[static_cast<std::size_t>(id)];
    return is_korean() ? e.ko : e.en;
}

std::string help_text(std::string_view command) {
    if (command.empty()) return render_main_help();
    for (const HelpPage& page : kHelpPages) {
        if (page.command == command) return render_page(page);
    }
    return render_main_help();
}

}  // namespace vibezoo::i18n
