// VibeZoo native -- Vietnamese help catalog.
// Mirrors en.hpp; empty fields fall back to the English catalog.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsVi = {
    /* tagline */ " — MCP server và bộ công cụ native cho Zoo Code",
    /* usage */ "Cách dùng: vibezoo <command> [flags]",
    /* label_commands */ "Lệnh",
    /* label_flags */ "Cờ",
    /* label_subcommands */ "Lệnh con",
    /* label_mark_auto_fix_flags */ "Cờ (mark-auto-fix)",
    /* label_example */ "Ví dụ",
    /* footer */ "Chạy \"vibezoo <command> --help\" để xem các cờ riêng của từng lệnh.",
    /* docs */ "Tài liệu: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsVi[] = {
    {"serve-stdio", "Chạy MCP stdio server (Zoo Code kết nối tại đây)"},
    {"install", "Cài đặt hoặc nâng cấp binary, mục MCP của Zoo Code và custom modes"},
    {"uninstall", "Xóa mục MCP của vibezoo và custom modes của VibeZoo"},
    {"doctor", "Kiểm tra sức khỏe chỉ đọc (9 mục kiểm tra; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "Liệt kê 6 công cụ MCP vz_* (--json)"},
    {"config default", "In config.json mặc định có sẵn"},
    {"config validate", "Kiểm tra %VIBEZOO_HOME%\\config.json"},
    {"error", "Quản lý danh sách lỗi cục bộ (mark-auto-fix)"},
    {"--version", "In phiên bản (--json để có định dạng máy đọc được)"},
};

inline constexpr HelpRowL kInstallFlagsVi[] = {
    {"--tools <target>",
     "Đích: all|zoo-code|antigravity|claude-code|cursor|cline (mặc định: all)"},
    {"--workspace <dir>",
     "Thư mục gốc workspace được nêu trong tóm tắt cài đặt (không ghi file)"},
    {"--clean-project <dir>", "Xóa mục vibezoo khỏi <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "Ghi đè thư mục nhận vibezoo.exe"},
    {"--zoo-settings <path>",
     "Đường dẫn mcp_settings.json của Zoo Code (hoặc thư mục chứa nó)"},
    {"--no-modes", "Bỏ qua custom_modes.yaml (custom modes của VibeZoo)"},
    {"--dry-run", "Báo cáo kế hoạch mà không ghi file nào"},
    {"--force", "Cài lại ngay cả khi binary đã cập nhật"},
    {"--json", "In báo cáo JSON ở định dạng máy đọc được"},
    {"-h, --help", "Hiển thị trợ giúp này"},
};

inline constexpr HelpRowL kUninstallFlagsVi[] = {
    {"--tools <target>",
     "Đích: all|zoo-code|antigravity|claude-code|cursor|cline (bắt buộc)"},
    {"--zoo-settings <path>",
     "Đường dẫn mcp_settings.json của Zoo Code (hoặc thư mục chứa nó)"},
    {"--json", "In báo cáo JSON ở định dạng máy đọc được"},
    {"-h, --help", "Hiển thị trợ giúp này"},
};

inline constexpr HelpRowL kDoctorFlagsVi[] = {
    {"--json", "In báo cáo JSON ở định dạng máy đọc được"},
    {"--workspace <dir>",
     "Thư mục workspace cần kiểm tra (mặc định: thư mục hiện tại)"},
    {"--zoo-settings <path>",
     "Đường dẫn mcp_settings.json của Zoo Code (hoặc thư mục chứa nó)"},
    {"-h, --help", "Hiển thị trợ giúp này"},
};

inline constexpr HelpRowL kListToolsFlagsVi[] = {
    {"--json", "In danh sách JSON ở định dạng máy đọc được"},
    {"-h, --help", "Hiển thị trợ giúp này"},
};

inline constexpr HelpRowL kConfigSubcommandsVi[] = {
    {"default", "In config.json mặc định có sẵn"},
    {"validate", "Kiểm tra %VIBEZOO_HOME%\\config.json và in {valid, errors}"},
    {"-h, --help", "Hiển thị trợ giúp này"},
};

inline constexpr HelpRowL kErrorFlagsVi[] = {
    {"--entry-id <id>", "ID của mục trong danh sách lỗi"},
    {"--success <true|false>", "Lần thử tự sửa có thành công hay không"},
    {"-h, --help", "Hiển thị trợ giúp này"},
};

inline constexpr HelpRowL kVersionFlagsVi[] = {
    {"--json", "In đối tượng JSON ở định dạng máy đọc được"},
    {"-h, --help", "Hiển thị trợ giúp này"},
};

inline constexpr HelpPageL kPagesVi[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Cách dùng: vibezoo serve-stdio",
        /* summary */ "Chạy MCP stdio server. Đọc các yêu cầu JSON-RPC 2.0 phân tách bằng "
                     "dòng mới (NDJSON)\ntừ stdin, ghi phản hồi ra stdout, không xuất byte "
                     "nào ra stderr,\nvà thoát với mã 0 khi stdin kết thúc (EOF).",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Cách dùng: vibezoo install [flags]",
        /* summary */ "Cài đặt hoặc nâng cấp binary vibezoo, mục MCP của Zoo Code và custom "
                     "modes\ncủa VibeZoo cho các công cụ được chọn.",
        /* rows_label */ "Cờ",
        /* rows */ kInstallFlagsVi,
        /* row_count */ std::size(kInstallFlagsVi),
        /* note */ "Lệnh này KHÔNG BAO GIỜ xóa dữ liệu người dùng và luôn ghi bản sao lưu "
                   ".bak\ntrước khi thay đổi file.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Cách dùng: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "Xóa mục MCP của vibezoo khỏi mcp_settings.json và các khối custom "
                     "mode\ncủa VibeZoo khỏi custom_modes.yaml.",
        /* rows_label */ "Cờ",
        /* rows */ kUninstallFlagsVi,
        /* row_count */ std::size(kUninstallFlagsVi),
        /* note */ "Xóa: mục MCP của vibezoo và custom modes của VibeZoo.\n"
                   "Giữ lại: vibezoo.exe, %VIBEZOO_HOME% (config, danh sách lỗi), mục MCP "
                   "của bên khác\nvà custom modes của bên khác. Bản sao lưu .bak được ghi "
                   "trước mỗi file\nbị thay đổi.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Cách dùng: vibezoo doctor [flags]",
        /* summary */ "Kiểm tra sức khỏe chỉ đọc: chạy 9 mục kiểm tra và báo cáo "
                     "healthy|degraded|critical.\nKhông bao giờ ghi lên đĩa.",
        /* rows_label */ "Cờ",
        /* rows */ kDoctorFlagsVi,
        /* row_count */ std::size(kDoctorFlagsVi),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Cách dùng: vibezoo list-tools [flags]",
        /* summary */ "Liệt kê 6 công cụ MCP vz_* cùng actions, trạng thái và tóm tắt của chúng.",
        /* rows_label */ "Cờ",
        /* rows */ kListToolsFlagsVi,
        /* row_count */ std::size(kListToolsFlagsVi),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Cách dùng: vibezoo config default|validate",
        /* summary */ "Xem cấu hình đang dùng và kiểm tra %VIBEZOO_HOME%\\config.json.",
        /* rows_label */ "Lệnh con",
        /* rows */ kConfigSubcommandsVi,
        /* row_count */ std::size(kConfigSubcommandsVi),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Cách dùng: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Quản lý danh sách lỗi cục bộ. mark-auto-fix ghi lại lần thử tự sửa "
                     "cho một\nmục có thành công hay không.",
        /* rows_label */ "Cờ (mark-auto-fix)",
        /* rows */ kErrorFlagsVi,
        /* row_count */ std::size(kErrorFlagsVi),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Cách dùng: vibezoo --version [--json]",
        /* summary */ "In phiên bản VibeZoo. --json in "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Cờ",
        /* rows */ kVersionFlagsVi,
        /* row_count */ std::size(kVersionFlagsVi),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogVi = {
    /* tag */ "vi",
    /* labels */ &kLabelsVi,
    /* pages */ kPagesVi,
    /* page_count */ std::size(kPagesVi),
    /* commands */ kCommandsVi,
    /* command_count */ std::size(kCommandsVi),
};

}  // namespace vibezoo::i18n::locales
