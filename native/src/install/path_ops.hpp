// VibeZoo native -- pure path/filesystem helpers for the installer
// (binary self-copy, self-probe, PATH entry algorithms; no registry IO).
// The PATH-entry string helpers declared in installer.hpp are implemented in
// path_ops.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace vibezoo::install {

// Canonical user-PATH entry for the default install location. Stored once;
// the expanded directory and the registry entry are derived from it.
inline constexpr const char* kUserPathEntry = "%USERPROFILE%\\.vibezoo\\bin";

struct LockingProcess {
    std::uint32_t pid = 0;
    std::string name;
};

struct BinaryInstallResult {
    bool ok = false;
    bool renamed_aside = false;
    std::filesystem::path old_path;
    std::string error;
    std::vector<LockingProcess> locking;
};

struct ProbeOutcome {
    bool ok = false;
    std::string version;
    int tool_count = 0;
    std::string error;
};

std::string win32_error_text(unsigned long code);

void touch_mtime(const std::filesystem::path& p);

// Copies <name> to <name>.bak.<YYYYMMDD_HHMMSS>; empty string on failure.
std::string make_backup(const std::filesystem::path& p);

bool path_is_directory_or_empty_name(const std::filesystem::path& p);

// Steps 5 + 6: stage to a temp file, flush, atomic replace with 6x OneDrive
// backoff, rename-aside fallback with rollback, post-copy SHA-256 assertion.
BinaryInstallResult install_binary_file(const std::filesystem::path& self,
                                        const std::filesystem::path& target,
                                        const std::string& self_hash);

// Step 7: hidden `<target> --version --json` self-probe (5 s timeout).
ProbeOutcome probe_binary(const std::filesystem::path& exe);

// Step 3: displaced `vibezoo.exe.old.*` binaries go to the Recycle Bin.
std::size_t sweep_displaced(const std::filesystem::path& bin_dir, bool dry_run);

// Default install directory derived from kUserPathEntry (the path is spelled
// once, in the entry constant).
std::filesystem::path canonical_user_bin_dir();
bool is_canonical_user_bin_dir(const std::filesystem::path& dir);

// Registration applies only when the default bin dir IS
// %USERPROFILE%\.vibezoo\bin (VIBEZOO_HOME not overridden). Sandboxes with a
// redirected VIBEZOO_HOME therefore never reach the real user registry.
bool user_path_entry_applies();

}  // namespace vibezoo::install
