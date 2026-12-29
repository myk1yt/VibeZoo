// VibeZoo native -- HTTP body charset detection and UTF-8 normalization.
#pragma once

#include <string>
#include <string_view>

namespace vibezoo::web {

// Normalizes an HTTP response body to UTF-8. Detection order: BOM
// (UTF-8 / UTF-16LE / UTF-16BE), the Content-Type charset parameter, a
// <meta charset> or <meta http-equiv="content-type"> declaration in the first
// 4 KiB, valid-UTF-8 passthrough, then vision::decode_text_bytes() heuristics.
// Returns the input unchanged when it is already UTF-8 or cannot be decoded.
std::string normalize_body_to_utf8(std::string_view content_type, std::string_view body);

// True when a Content-Type header denotes a textual payload that should be
// normalized to UTF-8 (text/*, JSON, XML, JavaScript, form data, ...).
bool is_textual_content_type(std::string_view content_type);

}  // namespace vibezoo::web
