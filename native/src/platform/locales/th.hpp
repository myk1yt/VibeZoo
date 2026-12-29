// VibeZoo native -- Thai help catalog.
// Mirrors en.hpp; empty fields fall back to the English catalog.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsTh = {
    /* tagline */ " — เซิร์ฟเวอร์ MCP และชุดเครื่องมือแบบเนทีฟสำหรับ Zoo Code",
    /* usage */ "การใช้งาน: vibezoo <command> [flags]",
    /* label_commands */ "คำสั่ง",
    /* label_flags */ "แฟล็ก",
    /* label_subcommands */ "คำสั่งย่อย",
    /* label_mark_auto_fix_flags */ "แฟล็ก (mark-auto-fix)",
    /* label_example */ "ตัวอย่าง",
    /* footer */ "เรียกใช้ \"vibezoo <command> --help\" เพื่อดูแฟล็กเฉพาะของแต่ละคำสั่ง",
    /* docs */ "เอกสาร: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsTh[] = {
    {"serve-stdio", "รันเซิร์ฟเวอร์ MCP แบบ stdio (Zoo Code เชื่อมต่อที่นี่)"},
    {"install", "ติดตั้งหรืออัปเกรดไบนารี, รายการ MCP ของ Zoo Code และ custom modes"},
    {"uninstall", "ลบรายการ MCP ของ vibezoo และ custom modes ของ VibeZoo"},
    {"doctor", "ตรวจสุขภาพแบบอ่านอย่างเดียว (9 รายการตรวจ; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "แสดงรายการเครื่องมือ MCP vz_* ทั้ง 6 ตัว (--json)"},
    {"config default", "พิมพ์ config.json ค่าเริ่มต้นที่ฝังมาในโปรแกรม"},
    {"config validate", "ตรวจสอบ %VIBEZOO_HOME%\\config.json"},
    {"error", "จัดการทะเบียนข้อผิดพลาดในเครื่อง (mark-auto-fix)"},
    {"--version", "พิมพ์เวอร์ชัน (--json สำหรับรูปแบบที่เครื่องอ่านได้)"},
};

inline constexpr HelpRowL kInstallFlagsTh[] = {
    {"--tools <target>",
     "เป้าหมาย: all|zoo-code|antigravity|claude-code|cursor|cline (ค่าเริ่มต้น: all)"},
    {"--workspace <dir>",
     "ไดเรกทอรีรากของเวิร์กสเปซที่รายงานในสรุปการติดตั้ง (ไม่มีการเขียนไฟล์)"},
    {"--clean-project <dir>", "ลบรายการของ vibezoo ออกจาก <dir>\\.roo\\mcp.json"},
    {"--bin-dir <dir>", "ระบุไดเรกทอรีที่จะรับ vibezoo.exe แทนค่าเริ่มต้น"},
    {"--zoo-settings <path>",
     "ระบุพาธของ mcp_settings.json ของ Zoo Code อย่างชัดเจน (หรือไดเรกทอรีที่ไฟล์อยู่)"},
    {"--no-modes", "ข้าม custom_modes.yaml (custom modes ของ VibeZoo)"},
    {"--dry-run", "แสดงแผนที่จะทำโดยไม่เขียนไฟล์ใด ๆ"},
    {"--force", "ติดตั้งใหม่แม้ไบนารีจะเป็นเวอร์ชันล่าสุดอยู่แล้ว"},
    {"--json", "พิมพ์รายงาน JSON ในรูปแบบที่เครื่องอ่านได้"},
    {"-h, --help", "แสดงความช่วยเหลือนี้"},
};

inline constexpr HelpRowL kUninstallFlagsTh[] = {
    {"--tools <target>",
     "เป้าหมาย: all|zoo-code|antigravity|claude-code|cursor|cline (จำเป็น)"},
    {"--zoo-settings <path>",
     "ระบุพาธของ mcp_settings.json ของ Zoo Code อย่างชัดเจน (หรือไดเรกทอรีที่ไฟล์อยู่)"},
    {"--json", "พิมพ์รายงาน JSON ในรูปแบบที่เครื่องอ่านได้"},
    {"-h, --help", "แสดงความช่วยเหลือนี้"},
};

inline constexpr HelpRowL kDoctorFlagsTh[] = {
    {"--json", "พิมพ์รายงาน JSON ในรูปแบบที่เครื่องอ่านได้"},
    {"--workspace <dir>",
     "ไดเรกทอรีเวิร์กสเปซที่จะตรวจ (ค่าเริ่มต้น: ไดเรกทอรีปัจจุบัน)"},
    {"--zoo-settings <path>",
     "ระบุพาธของ mcp_settings.json ของ Zoo Code อย่างชัดเจน (หรือไดเรกทอรีที่ไฟล์อยู่)"},
    {"-h, --help", "แสดงความช่วยเหลือนี้"},
};

inline constexpr HelpRowL kListToolsFlagsTh[] = {
    {"--json", "พิมพ์รายการ JSON ในรูปแบบที่เครื่องอ่านได้"},
    {"-h, --help", "แสดงความช่วยเหลือนี้"},
};

inline constexpr HelpRowL kConfigSubcommandsTh[] = {
    {"default", "พิมพ์ config.json ค่าเริ่มต้นที่ฝังมาในโปรแกรม"},
    {"validate", "ตรวจสอบ %VIBEZOO_HOME%\\config.json และพิมพ์ {valid, errors}"},
    {"-h, --help", "แสดงความช่วยเหลือนี้"},
};

inline constexpr HelpRowL kErrorFlagsTh[] = {
    {"--entry-id <id>", "ไอดีของรายการในทะเบียนข้อผิดพลาด"},
    {"--success <true|false>", "ระบุว่าความพยายามแก้ไขอัตโนมัติสำเร็จหรือไม่"},
    {"-h, --help", "แสดงความช่วยเหลือนี้"},
};

inline constexpr HelpRowL kVersionFlagsTh[] = {
    {"--json", "พิมพ์ออบเจ็กต์ JSON ในรูปแบบที่เครื่องอ่านได้"},
    {"-h, --help", "แสดงความช่วยเหลือนี้"},
};

inline constexpr HelpPageL kPagesTh[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "การใช้งาน: vibezoo serve-stdio",
        /* summary */ "รันเซิร์ฟเวอร์ MCP แบบ stdio อ่านคำขอ JSON-RPC 2.0 ที่แบ่งด้วยบรรทัดใหม่ "
                     "(NDJSON)\nจาก stdin, เขียนคำตอบลง stdout, ไม่สร้างข้อมูลใด ๆ บน stderr,\n"
                     "และออกด้วยรหัส 0 เมื่อ stdin สิ้นสุด (EOF)",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "การใช้งาน: vibezoo install [flags]",
        /* summary */ "ติดตั้งหรืออัปเกรดไบนารีของ vibezoo, รายการ MCP ของ Zoo Code "
                     "และ custom modes\nของ VibeZoo สำหรับเครื่องมือที่เลือก",
        /* rows_label */ "แฟล็ก",
        /* rows */ kInstallFlagsTh,
        /* row_count */ std::size(kInstallFlagsTh),
        /* note */ "คำสั่งนี้จะไม่ลบข้อมูลของผู้ใช้ และจะเขียนไฟล์สำรอง .bak "
                   "ก่อนแก้ไขไฟล์ทุกครั้ง",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "การใช้งาน: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "ลบรายการ MCP ของ vibezoo ออกจาก mcp_settings.json และบล็อก custom "
                     "mode ของ VibeZoo\nออกจาก custom_modes.yaml",
        /* rows_label */ "แฟล็ก",
        /* rows */ kUninstallFlagsTh,
        /* row_count */ std::size(kUninstallFlagsTh),
        /* note */ "ลบ: รายการ MCP ของ vibezoo และ custom modes ของ VibeZoo\n"
                   "คงไว้: vibezoo.exe, %VIBEZOO_HOME% (config, ทะเบียนข้อผิดพลาด), "
                   "รายการ MCP\nของตัวอื่นและ custom modes ของตัวอื่น ระบบจะเขียนไฟล์สำรอง "
                   ".bak ก่อนแก้ไข\nทุกไฟล์",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "การใช้งาน: vibezoo doctor [flags]",
        /* summary */ "ตรวจสุขภาพแบบอ่านอย่างเดียว: รันการตรวจ 9 รายการและรายงาน "
                     "healthy|degraded|critical.\nไม่เขียนลงดิสก์",
        /* rows_label */ "แฟล็ก",
        /* rows */ kDoctorFlagsTh,
        /* row_count */ std::size(kDoctorFlagsTh),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "การใช้งาน: vibezoo list-tools [flags]",
        /* summary */ "แสดงรายการเครื่องมือ MCP vz_* ทั้ง 6 ตัว พร้อม actions, สถานะ และสรุป",
        /* rows_label */ "แฟล็ก",
        /* rows */ kListToolsFlagsTh,
        /* row_count */ std::size(kListToolsFlagsTh),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "การใช้งาน: vibezoo config default|validate",
        /* summary */ "ตรวจสอบการตั้งค่าที่ใช้งานอยู่และตรวจความถูกต้องของ "
                     "%VIBEZOO_HOME%\\config.json",
        /* rows_label */ "คำสั่งย่อย",
        /* rows */ kConfigSubcommandsTh,
        /* row_count */ std::size(kConfigSubcommandsTh),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "การใช้งาน: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "จัดการทะเบียนข้อผิดพลาดในเครื่อง คำสั่ง mark-auto-fix บันทึกว่า"
                     "ความพยายาม\nแก้ไขอัตโนมัติของรายการสำเร็จหรือไม่",
        /* rows_label */ "แฟล็ก (mark-auto-fix)",
        /* rows */ kErrorFlagsTh,
        /* row_count */ std::size(kErrorFlagsTh),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "การใช้งาน: vibezoo --version [--json]",
        /* summary */ "พิมพ์เวอร์ชันของ VibeZoo --json พิมพ์ "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "แฟล็ก",
        /* rows */ kVersionFlagsTh,
        /* row_count */ std::size(kVersionFlagsTh),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogTh = {
    /* tag */ "th",
    /* labels */ &kLabelsTh,
    /* pages */ kPagesTh,
    /* page_count */ std::size(kPagesTh),
    /* commands */ kCommandsTh,
    /* command_count */ std::size(kCommandsTh),
};

}  // namespace vibezoo::i18n::locales
