// VibeZoo native -- locale resolution + catalog fallback engine.
// VIBEZOO_LANG selects the active catalog from kRegistry (trimmed, lowercased,
// '_'->'-'; exact tag match, then language-subtag prefix match, default "en").
// Every catalog field left empty (or nullptr) falls back to the English
// source-of-truth catalog in locales/en.hpp.
#include "i18n.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "platform/platform.hpp"
#include "locales/ar.hpp"
#include "locales/bg.hpp"
#include "locales/cs.hpp"
#include "locales/de.hpp"
#include "locales/en.hpp"
#include "locales/es.hpp"
#include "locales/fr.hpp"
#include "locales/he.hpp"
#include "locales/hu.hpp"
#include "locales/it.hpp"
#include "locales/ja.hpp"
#include "locales/ko.hpp"
#include "locales/locales.hpp"
#include "locales/pl.hpp"
#include "locales/pt-BR.hpp"
#include "locales/ru.hpp"
#include "locales/th.hpp"
#include "locales/tr.hpp"
#include "locales/vi.hpp"
#include "locales/zh-CN.hpp"
#include "locales/zh-TW.hpp"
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
        "usage: vibezoo [--version [--json]] | serve-stdio | install | uninstall --tools <target> [--zoo-settings <path>] [--json] | doctor [--json] [--workspace <dir>] [--zoo-settings <path>] | config default|validate | list-tools | error [--lang <tag>]",
        "사용법: vibezoo [--version [--json]] | serve-stdio | install | uninstall --tools <target> [--zoo-settings <경로>] [--json] | doctor [--json] [--workspace <dir>] [--zoo-settings <경로>] | config default|validate | list-tools | error [--lang <tag>]",
    },
    {
        "is not yet implemented in this build",
        "은(는) 아직 이 빌드에서 구현되지 않았습니다",
    },
}};

// ---------------------------------------------------------------------------
// Locale registry. Matching lowercases tags, so "pt-br" resolves the "pt-BR"
// catalog. Order is stable and part of the resolution contract: English first,
// then every other catalog sorted alphabetically by tag (the language-subtag
// prefix fallback picks the first match, e.g. "zh" -> zh-CN, "pt" -> pt-BR).
// ---------------------------------------------------------------------------
using locales::kCatalogAr;
using locales::kCatalogBg;
using locales::kCatalogCs;
using locales::kCatalogDe;
using locales::kCatalogEn;
using locales::kCatalogEs;
using locales::kCatalogFr;
using locales::kCatalogHe;
using locales::kCatalogHu;
using locales::kCatalogIt;
using locales::kCatalogJa;
using locales::kCatalogKo;
using locales::kCatalogPl;
using locales::kCatalogPtBR;
using locales::kCatalogRu;
using locales::kCatalogTh;
using locales::kCatalogTr;
using locales::kCatalogVi;
using locales::kCatalogZhCN;
using locales::kCatalogZhTW;

constexpr std::array<const LocaleCatalog*, 20> kRegistry = {
    &kCatalogEn,
    &kCatalogAr,
    &kCatalogBg,
    &kCatalogCs,
    &kCatalogDe,
    &kCatalogEs,
    &kCatalogFr,
    &kCatalogHe,
    &kCatalogHu,
    &kCatalogIt,
    &kCatalogJa,
    &kCatalogKo,
    &kCatalogPl,
    &kCatalogPtBR,
    &kCatalogRu,
    &kCatalogTh,
    &kCatalogTr,
    &kCatalogVi,
    &kCatalogZhCN,
    &kCatalogZhTW,
};

static_assert(kRegistry.size() == 20, "kRegistry must register all 20 locales");
static_assert(kCatalogEn.page_count == 8, "English catalog must define 8 pages");

constexpr bool registry_catalogs_valid() {
    for (const LocaleCatalog* c : kRegistry) {
        if (c == nullptr || c->tag.empty()) return false;
        if (c->command_count != kCatalogEn.command_count) return false;
        if (c->pages == nullptr) continue;
        if (c->page_count != kCatalogEn.page_count) return false;
        for (std::size_t i = 0; i < c->page_count; ++i) {
            if (c->pages[i].command != kCatalogEn.pages[i].command) return false;
            // FIX-069: every page's row count must match English exactly.
            if (c->pages[i].row_count != kCatalogEn.pages[i].row_count) return false;
        }
    }
    return true;
}

static_assert(registry_catalogs_valid(),
              "every catalog needs a non-empty tag, 8 pages in English command order, and "
              "identical row/command counts");

std::string normalize_lang(std::string_view raw) {
    std::string s{raw};
    const auto not_space = [](unsigned char c) { return std::isspace(c) == 0; };
    const std::size_t lead =
        static_cast<std::size_t>(std::find_if(s.begin(), s.end(), not_space) - s.begin());
    const std::size_t trail =
        static_cast<std::size_t>(std::find_if(s.rbegin(), s.rend(), not_space) - s.rbegin());
    s = s.substr(lead, s.size() - lead - trail);
    for (char& c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (c == '_') {
            c = '-';
        } else if (uc >= static_cast<unsigned char>('A') &&
                   uc <= static_cast<unsigned char>('Z')) {
            c = static_cast<char>(uc - 'A' + 'a');
        }
    }
    return s;
}

// Language subtag: everything before the first '-'.
std::string_view lang_subtag(std::string_view tag) {
    const std::size_t dash = tag.find('-');
    return dash == std::string_view::npos ? tag : tag.substr(0, dash);
}

// Global --lang override (set by main() from argv), normalized; empty = unset.
std::mutex g_override_mutex;
std::string g_override_locale;

std::string requested_lang() {
    {
        std::lock_guard<std::mutex> lock(g_override_mutex);
        if (!g_override_locale.empty()) return g_override_locale;
    }
    const char* env = std::getenv("VIBEZOO_LANG");
    return env == nullptr ? std::string{} : normalize_lang(env);
}

// Active catalog resolved from --lang override or VIBEZOO_LANG. Never nullptr.
const LocaleCatalog& resolve() {
    const std::string lang = requested_lang();
    if (lang.empty()) return kCatalogEn;
    for (const LocaleCatalog* c : kRegistry) {
        if (normalize_lang(c->tag) == lang) return *c;
    }
    const std::string_view wanted = lang_subtag(lang);
    for (const LocaleCatalog* c : kRegistry) {
        if (lang_subtag(normalize_lang(c->tag)) == wanted) return *c;
    }
    return kCatalogEn;
}

// ---------------------------------------------------------------------------
// Field-level fallback: a non-null locale field that is empty reuses the
// matching English field. pages[]/commands are index-mirrored to the English
// arrays; a shorter locale array contributes only its shared prefix (merge_rows
// below) — the English tail is NOT appended.
// ---------------------------------------------------------------------------
std::string_view pick_label(const LocaleCatalog& c,
                            std::string_view LocaleLabels::*field) {
    if (c.labels != nullptr) {
        const std::string_view v = c.labels->*field;
        if (!v.empty()) return v;
    }
    return kCatalogEn.labels->*field;
}

struct ResolvedPage {
    std::string_view usage;
    std::string_view summary;
    std::string_view rows_label;
    std::vector<HelpRowL> rows;  // merged; empty when the page has none
    std::string_view note;
    std::string_view example;
};

// Merges a locale row array over the English one: ALWAYS iterates all
// English rows (FIX-069: no std::min truncation); a missing or empty locale
// entry falls back to the English row per field.
std::vector<HelpRowL> merge_rows(const HelpRowL* en_rows,
                                          std::size_t en_count,
                                          const HelpRowL* loc_rows,
                                          std::size_t loc_count) {
    std::vector<HelpRowL> out;
    if (en_rows == nullptr) return out;
    out.reserve(en_count);
    for (std::size_t i = 0; i < en_count; ++i) {
        HelpRowL row = en_rows[i];
        if (loc_rows != nullptr && i < loc_count) {
            if (!loc_rows[i].key.empty()) row.key = loc_rows[i].key;
            if (!loc_rows[i].desc.empty()) row.desc = loc_rows[i].desc;
        }
        out.push_back(row);
    }
    return out;
}

ResolvedPage resolve_page(const LocaleCatalog& c, std::string_view command) {
    const auto& en_pages = kCatalogEn.pages;
    for (std::size_t i = 0; i < kCatalogEn.page_count; ++i) {
        if (en_pages[i].command != command) continue;
        const HelpPageL& en_page = en_pages[i];
        const HelpPageL* loc_page =
            (c.pages != nullptr && i < c.page_count && c.pages[i].command == command)
                ? &c.pages[i]
                : nullptr;
        ResolvedPage r;
        r.usage = (loc_page != nullptr && !loc_page->usage.empty()) ? loc_page->usage
                                                                    : en_page.usage;
        r.summary = (loc_page != nullptr && !loc_page->summary.empty()) ? loc_page->summary
                                                                        : en_page.summary;
        r.rows_label =
            (loc_page != nullptr && !loc_page->rows_label.empty()) ? loc_page->rows_label
                                                                   : en_page.rows_label;
        r.rows = merge_rows(en_page.rows, en_page.row_count,
                            loc_page != nullptr ? loc_page->rows : nullptr,
                            loc_page != nullptr ? loc_page->row_count : 0);
        r.note = (loc_page != nullptr && !loc_page->note.empty()) ? loc_page->note
                                                                  : en_page.note;
        r.example = (loc_page != nullptr && !loc_page->example.empty()) ? loc_page->example
                                                                        : en_page.example;
        return r;
    }
    return {};
}

std::vector<HelpRowL> resolve_commands(const LocaleCatalog& c) {
    return merge_rows(kCatalogEn.commands, kCatalogEn.command_count, c.commands,
                      c.commands != nullptr ? c.command_count : 0);
}

std::string render_rows(const std::vector<HelpRowL>& rows) {
    std::size_t width = 0;
    for (const HelpRowL& row : rows) {
        if (row.key.size() > width) width = row.key.size();
    }
    std::string out;
    for (const HelpRowL& row : rows) {
        out += "  ";
        out += row.key;
        out.append(width - row.key.size() + 2, ' ');
        out += row.desc;
        out += '\n';
    }
    return out;
}

std::string render_main_help(const LocaleCatalog& c) {
    std::string out;
    out += "vibezoo ";
    out += VIBEZOO_VERSION;
    out += pick_label(c, &LocaleLabels::tagline);
    out += "\n\n";
    out += pick_label(c, &LocaleLabels::usage);
    out += "\n\n";
    out += pick_label(c, &LocaleLabels::label_commands);
    out += ":\n";
    out += render_rows(resolve_commands(c));
    out += "\n";
    out += pick_label(c, &LocaleLabels::footer);
    out += "\n";
    out += pick_label(c, &LocaleLabels::docs);
    out += "\n";
    return out;
}

std::string render_page(const LocaleCatalog& c, const ResolvedPage& page) {
    std::string out;
    out += page.usage;
    out += "\n\n";
    out += page.summary;
    out += "\n";
    if (!page.rows_label.empty() && !page.rows.empty()) {
        out += "\n";
        out += page.rows_label;
        out += ":\n";
        out += render_rows(page.rows);
    }
    if (!page.note.empty()) {
        out += "\n";
        out += page.note;
        out += "\n";
    }
    if (!page.example.empty()) {
        out += "\n";
        out += pick_label(c, &LocaleLabels::label_example);
        out += ":\n  ";
        out += page.example;
        out += "\n";
    }
    return out;
}

}  // namespace

bool is_korean() { return active_tag() == "ko"; }

std::string_view language_tag() { return active_tag(); }

std::string_view active_tag() { return resolve().tag; }

void set_override_locale(std::string_view tag) {
    const std::string normalized = normalize_lang(tag);
    std::lock_guard<std::mutex> lock(g_override_mutex);
    g_override_locale = normalized;
}

std::string detect_system_locale() {
#ifdef _WIN32
    const LANGID langid = ::GetUserDefaultUILanguage();
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    const LCID lcid = MAKELCID(langid, SORT_DEFAULT);
    if (::LCIDToLocaleName(lcid, name, LOCALE_NAME_MAX_LENGTH, 0) == 0) return "en";
    const std::string raw = platform::utf16_to_utf8(name);
#else
    const char* env = std::getenv("LC_ALL");
    if (env == nullptr || *env == '\0') env = std::getenv("LC_MESSAGES");
    if (env == nullptr || *env == '\0') env = std::getenv("LANG");
    const std::string raw = (env == nullptr || *env == '\0') ? std::string{} : std::string(env);
#endif
    std::string tag = normalize_lang(raw);
    if (const std::size_t dot = tag.find('.'); dot != std::string::npos) tag.erase(dot);
    if (tag.empty()) return "en";
    for (const LocaleCatalog* c : kRegistry) {
        if (normalize_lang(c->tag) == tag) return std::string(c->tag);
    }
    const std::string_view wanted = lang_subtag(tag);
    for (const LocaleCatalog* c : kRegistry) {
        if (lang_subtag(normalize_lang(c->tag)) == wanted) return std::string(c->tag);
    }
    return "en";
}

std::string_view tr(Msg id) {
    const CatalogEntry& e = kCatalog[static_cast<std::size_t>(id)];
    return is_korean() ? e.ko : e.en;
}

std::string help_text(std::string_view command) {
    const LocaleCatalog& c = resolve();
    if (command.empty()) return render_main_help(c);
    const ResolvedPage page = resolve_page(c, command);
    if (page.usage.empty()) return render_main_help(c);  // unknown command
    return render_page(c, page);
}

}  // namespace vibezoo::i18n
