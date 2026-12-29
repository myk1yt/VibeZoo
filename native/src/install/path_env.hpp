// VibeZoo native -- Windows registry USER PATH registration
// (HKCU\Environment\Path; never the machine PATH, never admin, never setx).
// Non-fatal: failures are reported with the Win32 error code and the
// install/uninstall flow continues.
#pragma once

#include <string>

namespace vibezoo::install {

struct PathEntryOutcome {
    std::string status;  // added|exists|removed|absent|error|skipped|dry-run
    std::string error;
};

PathEntryOutcome update_user_path(bool add);

}  // namespace vibezoo::install
