// VibeZoo native -- multi-locale help catalog format.
// One LocaleCatalog per language, stored in locales/<tag>.hpp. Any string_view
// left empty falls back to the English catalog field, so a locale can be
// translated incrementally. pages[] must mirror the English page order.
#pragma once

#include <cstddef>
#include <string_view>

namespace vibezoo::i18n {

struct LocaleLabels {
    std::string_view tagline;
    std::string_view usage;
    std::string_view label_commands;
    std::string_view label_flags;
    std::string_view label_subcommands;
    std::string_view label_mark_auto_fix_flags;
    std::string_view label_example;
    std::string_view footer;
    std::string_view docs;
};

struct HelpRowL {
    std::string_view key;  // command/flag token, never translated
    std::string_view desc;
};

struct HelpPageL {
    std::string_view command;  // never translated; same order as English
    std::string_view usage;
    std::string_view summary;
    std::string_view rows_label;  // empty -> no rows section
    const HelpRowL* rows;         // nullptr -> English rows
    std::size_t row_count;
    std::string_view note;     // empty -> omitted
    std::string_view example;  // empty -> omitted
};

struct LocaleCatalog {
    std::string_view tag;  // BCP-47-ish: "en", "pt-BR", ...
    const LocaleLabels* labels;  // nullptr -> English labels
    const HelpPageL* pages;      // nullptr -> English pages
    std::size_t page_count;
    const HelpRowL* commands;  // top-level command table; nullptr -> English
    std::size_t command_count;
};

}  // namespace vibezoo::i18n
