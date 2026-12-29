// VibeZoo native -- tesseract CLI OCR (10 s timeout, silent absence fallback).
#include "vision/ocr_engine.hpp"

#include <string>
#include <vector>

#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "settings.hpp"

namespace vibezoo::vision {
namespace {

bool is_trim_char(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

std::string trim_copy(std::string_view s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && is_trim_char(s[begin])) ++begin;
    while (end > begin && is_trim_char(s[end - 1])) --end;
    return std::string(s.substr(begin, end - begin));
}

int count_words(std::string_view text) {
    int words = 0;
    bool in_word = false;
    for (const char c : text) {
        if (is_trim_char(c)) {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            ++words;
        }
    }
    return words;
}

int count_lines(std::string_view text) {
    int lines = 0;
    bool has_content = false;
    for (const char c : text) {
        if (c == '\n') {
            if (has_content) ++lines;
            has_content = false;
        } else if (!is_trim_char(c)) {
            has_content = true;
        }
    }
    if (has_content) ++lines;
    return lines;
}

// Strict tesseract language allowlist: length 1..64, first char [A-Za-z0-9],
// remaining [A-Za-z0-9_+-]. Blocks path separators, dots, colons, spaces and
// UNC prefixes (\\host\share -> SMB NTLMv2 leak) from reaching `-l`.
bool is_valid_ocr_lang(std::string_view lang) {
    if (lang.empty() || lang.size() > 64) return false;
    const auto alnum = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    if (!alnum(lang[0])) return false;
    for (std::size_t i = 1; i < lang.size(); ++i) {
        const char c = lang[i];
        if (!(alnum(c) || c == '_' || c == '+' || c == '-')) return false;
    }
    return true;
}

OcrResult run_once(const std::filesystem::path& image_path, const std::wstring& lang) {
    OcrResult result;
    platform::ProcessSpec spec;
    std::wstring resolved;
    const auto& configured = settings::instance().inspect.tesseract_path;
    if (!configured.empty()) {
        const std::filesystem::path path = platform::path_from_utf8(configured);
        std::error_code ec;
        if (!path.is_absolute() || !std::filesystem::is_regular_file(path, ec)) {
            result.available = false;
            result.error = "configured tesseract_path must be an absolute path to an existing file";
            return result;
        }
        resolved = path.wstring();
    } else {
        resolved = platform::resolve_executable(L"tesseract");
    }
    if (resolved.empty()) {
        result.available = false;
        result.error = "tesseract not found on PATH";
        return result;
    }
    spec.command = resolved;
    spec.args = {image_path.wstring(), L"stdout", L"-l", lang};
    spec.timeout_ms = 10000;
    spec.max_output_bytes = 1024 * 1024;

    platform::ProcessResult proc;
    try {
        proc = platform::ProcessRunner::run(spec);
    } catch (const std::exception& e) {
        result.available = false;
        result.error = e.what();
        if (result.error.empty()) result.error = "tesseract invocation failed";
        return result;
    }
    result.available = true;
    if (proc.timed_out) {
        result.timed_out = true;
        result.error = "tesseract timed out after 10 s";
        return result;
    }
    if (proc.exit_code != 0) {
        result.error = trim_copy(proc.stderr_text);
        if (result.error.empty()) {
            result.error = "tesseract exited with code " + std::to_string(proc.exit_code);
        }
        return result;
    }
    result.ok = true;
    result.text = trim_copy(proc.stdout_text);
    result.word_count = count_words(result.text);
    result.line_count = count_lines(result.text);
    return result;
}

}  // namespace

OcrResult run_ocr(const std::filesystem::path& image_path, std::string_view language,
                  bool allow_english_fallback) {
    const std::string requested = language.empty() ? std::string("eng") : std::string(language);
    if (!is_valid_ocr_lang(requested)) {
        OcrResult invalid;
        invalid.ok = false;
        invalid.error = "invalid ocr_lang";
        return invalid;
    }
    std::wstring wide_lang = platform::utf8_to_utf16(requested);
    if (wide_lang.empty()) wide_lang = L"eng";

    OcrResult first = run_once(image_path, wide_lang);
    if (!first.available) return first;
    first.language = requested;
    if (first.ok) return first;

    // A timeout already burned the full 10 s budget: skip the second retry.
    if (allow_english_fallback && requested != "eng" && !first.timed_out) {
        OcrResult second = run_once(image_path, L"eng");
        if (second.ok) {
            second.language = "eng";
            return second;
        }
    }
    return first;
}

}  // namespace vibezoo::vision
