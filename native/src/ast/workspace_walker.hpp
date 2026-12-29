#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vibezoo::ast {

struct WalkOptions {
    std::vector<std::string> exclude;
    std::uint64_t max_file_bytes = 8u * 1024u * 1024u;
    std::size_t* skipped_oversized = nullptr;
};

// Walks source files under root. `only_dir` (non-empty) restricts the walk to
// that subtree (still relative to root for ignore matching and display).
std::vector<std::filesystem::path> walk_workspace(const std::filesystem::path& root,
                                                  std::string_view file_patterns = "",
                                                  bool sources_only = true,
                                                  const std::filesystem::path& only_dir = {},
                                                  const WalkOptions* options = nullptr);

bool matches_file_patterns(const std::filesystem::path& root,
                           const std::filesystem::path& path,
                           std::string_view patterns);

std::string relative_display(const std::filesystem::path& root,
                             const std::filesystem::path& path);

// Windows reparse tag predicate: true only for traversal reparse points
// (IO_REPARSE_TAG_SYMLINK, IO_REPARSE_TAG_MOUNT_POINT). Cloud placeholders
// (OneDrive Files On-Demand), ProjFS etc. return false.
bool is_traversal_reparse_tag(std::uint32_t tag) noexcept;

}  // namespace vibezoo::ast
