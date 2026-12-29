// VibeZoo native -- pure C++ SSA v3 image statistics over stb_image (blueprint §5.4).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vibezoo::vision {

inline constexpr std::size_t kMaxImageBytes = 50u * 1024u * 1024u;  // 50 MiB read cap
inline constexpr std::uint64_t kMaxImagePixels = 50'000'000ULL;     // 50 MP pre-decode cap

struct ImageProbe {
    bool ok = false;
    int width = 0;
    int height = 0;
    int components = 0;
    std::string error;
    // Machine-readable failure class ("" when ok): "webp_unsupported" for a
    // valid RIFF/WEBP container that stb_image cannot decode.
    std::string code;
};

// stbi_info_from_memory pre-decode guard: rejects unreadable headers,
// non-positive dimensions and images above kMaxImagePixels.
ImageProbe probe_image_bytes(const std::uint8_t* data, std::size_t size);

struct RgbImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;  // width * height * 3, row-major RGB
    bool valid() const;
};

std::optional<RgbImage> decode_rgb(const std::uint8_t* data, std::size_t size,
                                   std::string* error = nullptr);
RgbImage resize_rgb(const RgbImage& source, int new_width, int new_height);
bool encode_jpeg(const RgbImage& image, int quality, std::vector<std::uint8_t>& out_jpeg);

struct SsaOptions {
    std::string detail = "auto";  // auto | low | high
    std::string file_name;
    std::size_t file_size = 0;
};

struct DominantColor {
    std::string name;
    double percent = 0.0;
    int r = 0;
    int g = 0;
    int b = 0;
};

struct SsaResult {
    bool ok = false;
    std::string error;
    std::string markdown;
    int original_width = 0;
    int original_height = 0;
    int analysis_width = 0;
    int analysis_height = 0;
    std::string resolved_detail;  // low | high
    std::vector<DominantColor> dominant_colors;
    double foreground_percent = 0.0;
    std::string texture_type;
};

SsaResult analyze_ssa_v3(const std::uint8_t* data, std::size_t size, const SsaOptions& options);
// Pre-decoded overload: callers that already decoded the pixel buffer (single
// decode for SSA + inline thumbnail) analyze it directly.
SsaResult analyze_ssa_v3(const RgbImage& image, const SsaOptions& options);

}  // namespace vibezoo::vision
