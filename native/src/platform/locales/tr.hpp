// VibeZoo native -- Turkish help catalog. Mirrors en.hpp; empty fields fall
// back to the English strings.
#pragma once

#include "platform/locales/locales.hpp"

namespace vibezoo::i18n::locales {

inline constexpr LocaleLabels kLabelsTr = {
    /* tagline */ " — Zoo Code için yerel MCP sunucusu ve araç seti",
    /* usage */ "Kullanım: vibezoo <command> [flags]",
    /* label_commands */ "Komutlar",
    /* label_flags */ "Bayraklar",
    /* label_subcommands */ "Alt komutlar",
    /* label_mark_auto_fix_flags */ "Bayraklar (mark-auto-fix)",
    /* label_example */ "Örnek",
    /* footer */ "Komutaya özel bayraklar için \"vibezoo <command> --help\" çalıştırın.",
    /* docs */ "Belgeler: https://github.com/myk1yt/VibeZoo",
};

inline constexpr HelpRowL kCommandsTr[] = {
    {"serve-stdio", "MCP stdio sunucusunu çalıştır (Zoo Code buraya bağlanır)"},
    {"install", "İkili dosyayı, Zoo Code MCP girdisini, özel modları kur veya yükselt"},
    {"uninstall", "vibezoo MCP girdisini ve VibeZoo özel modlarını kaldır"},
    {"doctor", "Salt okunur sağlık kontrolü (9 kontrol; --json, --workspace <dir>, --zoo-settings <path>)"},
    {"list-tools", "6 vz_* MCP aracını listele (--json)"},
    {"config default", "Yerleşik varsayılan config.json dosyasını yazdır"},
    {"config validate", "%VIBEZOO_HOME%\\config.json dosyasını doğrula"},
    {"error", "Yerel hata kaydını yönet (mark-auto-fix)"},
    {"--version", "Sürümü yazdır (makine okunabilir için --json)"},
};

inline constexpr HelpRowL kInstallFlagsTr[] = {
    {"--tools <target>",
     "Hedef(ler): all|zoo-code|antigravity|claude-code|cursor|cline (varsayılan: all)"},
    {"--workspace <dir>",
     "Kurulum özetinde bildirilen çalışma alanı kökü (yazma yok)"},
    {"--clean-project <dir>", "<dir>\\.roo\\mcp.json dosyasından vibezoo girdisini kaldır"},
    {"--bin-dir <dir>", "vibezoo.exe dosyasını alan dizini geçersiz kıl"},
    {"--zoo-settings <path>",
     "Zoo Code mcp_settings.json dosyasının açık yolu (veya dizini)"},
    {"--no-modes", "custom_modes.yaml dosyasını atla (VibeZoo özel modları)"},
    {"--dry-run", "Hiç dosya yazmadan planı raporla"},
    {"--force", "İkili dosya güncel olsa bile yeniden kur"},
    {"--json", "Makine okunabilir JSON raporunu yazdır"},
    {"-h, --help", "Bu yardımı göster"},
};

inline constexpr HelpRowL kUninstallFlagsTr[] = {
    {"--tools <target>",
     "Hedef(ler): all|zoo-code|antigravity|claude-code|cursor|cline (zorunlu)"},
    {"--zoo-settings <path>",
     "Zoo Code mcp_settings.json dosyasının açık yolu (veya dizini)"},
    {"--json", "Makine okunabilir JSON raporunu yazdır"},
    {"-h, --help", "Bu yardımı göster"},
};

inline constexpr HelpRowL kDoctorFlagsTr[] = {
    {"--json", "Makine okunabilir JSON raporunu yazdır"},
    {"--workspace <dir>",
     "İncelenecek çalışma alanı dizini (varsayılan: geçerli dizin)"},
    {"--zoo-settings <path>",
     "Zoo Code mcp_settings.json dosyasının açık yolu (veya dizini)"},
    {"-h, --help", "Bu yardımı göster"},
};

inline constexpr HelpRowL kListToolsFlagsTr[] = {
    {"--json", "Makine okunabilir JSON listesini yazdır"},
    {"-h, --help", "Bu yardımı göster"},
};

inline constexpr HelpRowL kConfigSubcommandsTr[] = {
    {"default", "Yerleşik varsayılan config.json dosyasını yazdır"},
    {"validate", "%VIBEZOO_HOME%\\config.json dosyasını doğrula ve {valid, errors} yazdır"},
    {"-h, --help", "Bu yardımı göster"},
};

inline constexpr HelpRowL kErrorFlagsTr[] = {
    {"--entry-id <id>", "Hata kaydı girdisinin kimliği"},
    {"--success <true|false>", "Otomatik düzeltme girişiminin başarılı olup olmadığı"},
    {"-h, --help", "Bu yardımı göster"},
};

inline constexpr HelpRowL kVersionFlagsTr[] = {
    {"--json", "Makine okunabilir JSON nesnesini yazdır"},
    {"-h, --help", "Bu yardımı göster"},
};

inline constexpr HelpPageL kPagesTr[] = {
    {
        /* command */ "serve-stdio",
        /* usage */ "Kullanım: vibezoo serve-stdio",
        /* summary */ "MCP stdio sunucusunu çalıştır. stdin'den satırlarla ayrılmış "
                      "JSON-RPC 2.0\n(NDJSON) isteklerini okur, yanıtları stdout'a "
                      "yazar, stderr'e 0 bayt\nyazar ve stdin EOF'ta 0 koduyla çıkar.",
        /* rows_label */ "",
        /* rows */ nullptr,
        /* row_count */ 0,
        /* note */ "",
        /* example */ "",
    },
    {
        /* command */ "install",
        /* usage */ "Kullanım: vibezoo install [flags]",
        /* summary */ "vibezoo ikili dosyasını, Zoo Code MCP girdisini\n"
                      "ve seçilen araçlar için VibeZoo özel modlarını kurar veya yükseltir.",
        /* rows_label */ "Bayraklar",
        /* rows */ kInstallFlagsTr,
        /* row_count */ std::size(kInstallFlagsTr),
        /* note */ "Bu komut kullanıcı verisini ASLA silmez ve dosyaları\n"
                   "değiştirmeden önce her zaman .bak yedeği yazar.",
        /* example */ "vibezoo install --tools zoo-code --zoo-settings "
                      "\"%APPDATA%\\Code\\User\\globalStorage\\zoocodeorganization."
                      "zoo-code\\settings\\mcp_settings.json\" --json",
    },
    {
        /* command */ "uninstall",
        /* usage */ "Kullanım: vibezoo uninstall --tools zoo-code [flags]",
        /* summary */ "mcp_settings.json dosyasından vibezoo MCP girdisini ve "
                      "custom_modes.yaml\ndosyasından VibeZoo özel mod bloklarını kaldırır.",
        /* rows_label */ "Bayraklar",
        /* rows */ kUninstallFlagsTr,
        /* row_count */ std::size(kUninstallFlagsTr),
        /* note */ "Kaldırır: vibezoo MCP girdisi ve VibeZoo özel modları.\n"
                   "Bırakır: vibezoo.exe, %VIBEZOO_HOME% (config, hata kaydı),\n"
                   "yabancı MCP girdileri ve yabancı özel modlar. Her değiştirilen\n"
                   "dosyadan önce bir .bak yedeği yazılır.",
        /* example */ "vibezoo uninstall --tools zoo-code --json",
    },
    {
        /* command */ "doctor",
        /* usage */ "Kullanım: vibezoo doctor [flags]",
        /* summary */ "Salt okunur sağlık kontrolü: 9 kontrol çalıştırır ve "
                      "healthy|degraded|critical\nbildirir. Diske asla yazmaz.",
        /* rows_label */ "Bayraklar",
        /* rows */ kDoctorFlagsTr,
        /* row_count */ std::size(kDoctorFlagsTr),
        /* note */ "",
        /* example */ "vibezoo doctor --workspace . --json",
    },
    {
        /* command */ "list-tools",
        /* usage */ "Kullanım: vibezoo list-tools [flags]",
        /* summary */ "6 vz_* MCP aracını eylemleri, durumu ve özetiyle listeler.",
        /* rows_label */ "Bayraklar",
        /* rows */ kListToolsFlagsTr,
        /* row_count */ std::size(kListToolsFlagsTr),
        /* note */ "",
        /* example */ "vibezoo list-tools --json",
    },
    {
        /* command */ "config",
        /* usage */ "Kullanım: vibezoo config default|validate",
        /* summary */ "Etkin yapılandırmayı inceleyin ve "
                      "%VIBEZOO_HOME%\\config.json dosyasını doğrulayın.",
        /* rows_label */ "Alt komutlar",
        /* rows */ kConfigSubcommandsTr,
        /* row_count */ std::size(kConfigSubcommandsTr),
        /* note */ "",
        /* example */ "vibezoo config validate",
    },
    {
        /* command */ "error",
        /* usage */ "Kullanım: vibezoo error mark-auto-fix --entry-id <id> --success <true|false>",
        /* summary */ "Yerel hata kaydını yönetir. mark-auto-fix, bir girdi için "
                      "otomatik düzeltme\ngirişiminin başarılı olup olmadığını kaydeder.",
        /* rows_label */ "Bayraklar (mark-auto-fix)",
        /* rows */ kErrorFlagsTr,
        /* row_count */ std::size(kErrorFlagsTr),
        /* note */ "",
        /* example */ "vibezoo error mark-auto-fix --entry-id 3f2a9c --success true",
    },
    {
        /* command */ "--version",
        /* usage */ "Kullanım: vibezoo --version [--json]",
        /* summary */ "VibeZoo sürümünü yazdırır. --json şunu yazdırır: "
                      "{\"name\",\"version\",\"protocolVersion\",\"toolCount\"}.",
        /* rows_label */ "Bayraklar",
        /* rows */ kVersionFlagsTr,
        /* row_count */ std::size(kVersionFlagsTr),
        /* note */ "",
        /* example */ "vibezoo --version --json",
    },
};

inline constexpr LocaleCatalog kCatalogTr = {
    /* tag */ "tr",
    /* labels */ &kLabelsTr,
    /* pages */ kPagesTr,
    /* page_count */ std::size(kPagesTr),
    /* commands */ kCommandsTr,
    /* command_count */ std::size(kCommandsTr),
};

}  // namespace vibezoo::i18n::locales
