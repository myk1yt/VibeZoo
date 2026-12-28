// VibeZoo native -- streaming HTML to Markdown converter (blueprint §5.5 #5).
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace vibezoo::web {

// Linear-time state-machine tokenizer (zero regex). Drops script/style/noscript/
// svg/nav/footer/aside/head subtrees and converts headings, lists, links, inline
// code, pre blocks and tables into Markdown, truncated at max_length bytes.
std::string html_to_markdown(std::string_view html, std::size_t max_length = 50000);

// Removes tags and decodes entities; collapses whitespace to single spaces.
std::string strip_html_tags(std::string_view html);

// Decodes HTML entities (&amp; &#123; &#x1F; &mdash; ...) in a text fragment.
std::string decode_html_entities(std::string_view text);

}  // namespace vibezoo::web
