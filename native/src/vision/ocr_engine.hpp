// VibeZoo native -- tesseract CLI OCR bridge (blueprint §5.4).
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace vibezoo::vision {

struct OcrResult {
    bool available = false;  // tesseract was found and executed
    bool ok = false;         // exit code 0
    std::string engine = "tesseract";
    std::string language;
    std::string text;
    std::string error;
    int word_count = 0;
    int line_count = 0;
};

// Runs `tesseract <image> stdout -l <language>` (10 s timeout) through
// platform::ProcessRunner. Absent tesseract -> available=false with an explicit error.
OcrResult run_ocr(const std::filesystem::path& image_path, std::string_view language,
                  bool allow_english_fallback = true);

}  // namespace vibezoo::vision
