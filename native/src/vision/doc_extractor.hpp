// VibeZoo native -- DOCX/PDF/text extraction and encoding detection (blueprint §5.4).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace vibezoo::vision {

struct DocExtractResult {
    bool ok = false;
    std::string kind;  // "docx" | "pdf"
    std::string text;
    std::string error;
    int pages = 0;
    int paragraphs = 0;
    int tables = 0;
};

// DOCX via vendored miniz (mz_zip_reader over memory, streaming extract with
// a shared 64 MiB XML cap) + lightweight XML text/table extractor over
// word/document.xml and word/{header*,footer*,footnotes,comments}.xml.
DocExtractResult extract_docx(const std::filesystem::path& path);

// PDF via `pdftotext -enc UTF-8 <file> -` (10 s timeout); clean diagnostic
// when the CLI is absent or the PDF cannot be parsed.
DocExtractResult extract_pdf(const std::filesystem::path& path);

struct TextDecodeResult {
    bool ok = false;
    std::string text;      // UTF-8
    std::string encoding;  // utf-8 | utf-8-sig | utf-16le | utf-16be | cp949 | shift-jis | latin-1
};

// UTF-8 when valid; else CP949/EUC-KR heuristic; else Shift-JIS; else Latin-1.
TextDecodeResult decode_text_bytes(const std::uint8_t* data, std::size_t size);

bool is_valid_utf8(const std::uint8_t* data, std::size_t size);

// XML/HTML entity decoder over extracted document text (exposed for tests).
std::string decode_xml_entities(std::string_view in);

}  // namespace vibezoo::vision
