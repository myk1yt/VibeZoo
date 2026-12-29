// VibeZoo native -- HTML to Markdown conversion and text extraction.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace vibezoo::web {

// Converts HTML to Markdown with linear-time tag and entity scanning. Script,
// style, and other non-content subtrees are omitted. Output is limited to
// max_length bytes and out_truncated reports whether content was omitted.
std::string html_to_markdown(std::string_view html, std::size_t max_length = 50000,
                             bool* out_truncated = nullptr);

// Removes tags and decodes entities; collapses whitespace to single spaces.
std::string strip_html_tags(std::string_view html);

// Decodes HTML entities (&amp; &#123; &#x1F; &mdash; ...) in a text fragment.
std::string decode_html_entities(std::string_view text);

}  // namespace vibezoo::web
