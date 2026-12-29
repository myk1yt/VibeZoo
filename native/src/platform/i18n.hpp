// VibeZoo native -- minimal locale catalog.
// Compiled-in EN + KO tables; VIBEZOO_LANG env override ("ko"/"korean" -> Korean,
// anything else -> English). Runtime JSON override is intentionally deferred
// (Phase 4); only strings actually used by Phase-1 code live here.
#pragma once

#include <string>
#include <string_view>

namespace vibezoo::i18n {

enum class Msg {
    CliUsage,           // one-line CLI usage summary
    CliNotImplemented,  // "subcommand X is not yet implemented in this build"
};

// Active language resolved from VIBEZOO_LANG (or a --lang CLI override).
bool is_korean();
std::string_view language_tag();  // resolved tag ("en", "ko", ... once added)
std::string_view active_tag();    // resolved BCP-47 tag, "en" when unmatched

// Global `--lang <tag>` override set by main() before subcommand parsing.
// Stored normalized; an empty tag clears the override.
void set_override_locale(std::string_view tag);

// OS UI locale mapped to a supported catalog tag ("ko", "ja", ...); returns
// "en" when the OS locale is unsupported or cannot be read.
std::string detect_system_locale();

std::string_view tr(Msg id);

// Localized help screens (help_* catalog family), LF line endings with a
// trailing newline. `command` is "" for the top-level `vibezoo --help` screen
// or one of "serve-stdio", "install", "uninstall", "doctor", "list-tools",
// "config", "error", "--version"; unknown names render the top-level screen.
std::string help_text(std::string_view command);

}  // namespace vibezoo::i18n
