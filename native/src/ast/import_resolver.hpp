#pragma once

#include <filesystem>
#include <string_view>

namespace vibezoo::ast::imports {

bool path_is_within(const std::filesystem::path& root, const std::filesystem::path& candidate);

// Returns an empty path when the specifier is external, unsafe, or absent.
std::filesystem::path resolve_import(const std::filesystem::path& root,
                                     const std::filesystem::path& from,
                                     std::string_view specifier,
                                     std::string_view language);

}  // namespace vibezoo::ast::imports
