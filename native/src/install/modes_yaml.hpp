// VibeZoo native -- custom_modes.yaml block-scalar-safe merger (§7.4).
// Parses the sequence into indentation-aware item blocks so mode bodies with
// `|` / `>` block scalars are never split at a column-0-looking line.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "install/installer.hpp"

namespace vibezoo::install {

struct ModeBlock {
    std::string slug;
    std::vector<std::string> core;      // item lines without trailing trivia
    std::vector<std::string> trailing;  // blank / comment separator lines
};

struct ModesDoc {
    bool has_key = false;
    bool parse_error = false;            // file cannot be merged safely (FIX-065)
    std::string error;                   // human-readable parse error message
    int item_indent = 0;                 // indentation of the sequence items
    std::vector<std::string> header;     // lines before customModes:
    std::vector<std::string> pre_items;  // trivia between key and first item
    std::vector<ModeBlock> items;
    std::vector<std::string> footer;     // top-level content after customModes
};

ModesDoc parse_modes_document(std::string_view text);

FileOpResult merge_custom_modes(const std::filesystem::path& modes_file, bool dry_run);
FileOpResult remove_vibezoo_modes(const std::filesystem::path& modes_file);

// inspect_custom_modes, render_merged_custom_modes and
// render_custom_modes_without_vibezoo are declared in installer.hpp.

}  // namespace vibezoo::install
