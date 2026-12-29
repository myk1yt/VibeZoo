// VibeZoo native -- pure C++ SSA v3 analysis (no OpenCV) over stb_image.
#include "vision/ssa_engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <string>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4668)
#endif
#define STBI_NO_STDIO
#define STBI_WRITE_NO_STDIO
#include "stb/stb_image.h"
#include "stb/stb_image_resize2.h"
#include "stb/stb_image_write.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace vibezoo::vision {

bool RgbImage::valid() const {
    if (width <= 0 || height <= 0) return false;
    const std::size_t need =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3u;
    return pixels.size() == need;
}

namespace {

std::string format_str(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n <= 0) return std::string();
    if (static_cast<std::size_t>(n) < sizeof(buf)) {
        return std::string(buf, static_cast<std::size_t>(n));
    }
    std::string out(static_cast<std::size_t>(n) + 1, '\0');
    va_start(args, fmt);
    std::vsnprintf(out.data(), out.size(), fmt, args);
    va_end(args);
    out.resize(static_cast<std::size_t>(n));
    return out;
}

struct HsvValues {
    int h = 0;  // 0..179 (OpenCV scale = degrees / 2)
    int s = 0;  // 0..255
    int v = 0;  // 0..255
};

HsvValues rgb_to_hsv(int r8, int g8, int b8) {
    const int r = r8, g = g8, b = b8;
    const int mx = std::max(r, std::max(g, b));
    const int mn = std::min(r, std::min(g, b));
    const int delta = mx - mn;
    int h = 0;
    if (delta > 0) {
        if (mx == r) {
            h = (60 * (g - b)) / delta;
        } else if (mx == g) {
            h = 120 + (60 * (b - r)) / delta;
        } else {
            h = 240 + (60 * (r - g)) / delta;
        }
        if (h < 0) h += 360;
        h /= 2;
        if (h > 179) h = 179;
    }
    const int s = mx == 0 ? 0 : (delta * 255) / mx;
    return HsvValues{h, s, mx};
}

std::string color_name(int r, int g, int b) {
    if (std::max(r, std::max(g, b)) < 50) return "Black";
    if (std::min(r, std::min(g, b)) > 200) return "White";
    if (std::abs(r - g) < 30 && std::abs(g - b) < 30) return "Gray";
    if (r > g && r > b) return r > 2 * std::max(g, b) ? "Red" : "Brown";
    if (g > r && g > b) return "Green";
    if (b > r && b > g) return "Blue";
    if (r > b && g > b) return "Yellow";
    if (b > r && g > r) return "Cyan";
    return format_str("RGB(%d,%d,%d)", r, g, b);
}

void jpeg_sink(void* context, void* data, int size) {
    if (context == nullptr || data == nullptr || size <= 0) return;
    auto* out = static_cast<std::vector<std::uint8_t>*>(context);
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    out->insert(out->end(), bytes, bytes + size);
}

std::string resolve_detail(const std::string& requested, std::size_t file_size,
                           std::uint64_t pixels) {
    if (requested == "low") return "low";
    if (requested == "high") return "high";
    if (file_size > 2u * 1024u * 1024u) return "low";
    if (file_size > 512u * 1024u) return pixels > 2'000'000ULL ? "low" : "high";
    if (pixels > 4'000'000ULL) return "low";
    return "high";
}

int otsu_threshold(const std::vector<std::uint32_t>& hist, std::uint64_t total) {
    if (total == 0) return 0;
    double sum_all = 0.0;
    for (int i = 0; i < 256; ++i) sum_all += static_cast<double>(i) * hist[static_cast<std::size_t>(i)];
    double weight_bg = 0.0;
    double sum_bg = 0.0;
    double best_var = -1.0;
    int best_t = 0;
    for (int t = 0; t < 256; ++t) {
        weight_bg += static_cast<double>(hist[static_cast<std::size_t>(t)]);
        if (weight_bg <= 0.0) continue;
        const double weight_fg = static_cast<double>(total) - weight_bg;
        if (weight_fg <= 0.0) break;
        sum_bg += static_cast<double>(t) * hist[static_cast<std::size_t>(t)];
        const double mean_bg = sum_bg / weight_bg;
        const double mean_fg = (sum_all - sum_bg) / weight_fg;
        const double diff = mean_bg - mean_fg;
        const double var = weight_bg * weight_fg * diff * diff;
        if (var > best_var) {
            best_var = var;
            best_t = t;
        }
    }
    return best_t;
}

struct MedianBucket {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    std::size_t count = 0;
};

void median_cut(const std::vector<std::array<float, 3>>& pixels, int depth,
                std::vector<MedianBucket>& out) {
    if (pixels.empty()) return;
    int channel = 0;
    float best_range = -1.0f;
    for (int c = 0; c < 3; ++c) {
        const std::size_t ci = static_cast<std::size_t>(c);
        float mn = pixels[0][ci];
        float mx = mn;
        for (const auto& p : pixels) {
            mn = std::min(mn, p[ci]);
            mx = std::max(mx, p[ci]);
        }
        const float range = mx - mn;
        if (range > best_range) {
            best_range = range;
            channel = c;
        }
    }
    // A uniform bucket cannot be split further: stop here so its full pixel
    // count stays in one bucket instead of leaking count into duplicate
    // sub-buckets (the dominant-color ordering depends on honest counts).
    if (depth <= 0 || pixels.size() < 16 || best_range <= 0.0f) {
        double r = 0.0, g = 0.0, b = 0.0;
        for (const auto& p : pixels) {
            r += p[0];
            g += p[1];
            b += p[2];
        }
        const double inv = 1.0 / static_cast<double>(pixels.size());
        out.push_back({r * inv, g * inv, b * inv, pixels.size()});
        return;
    }
    std::vector<std::array<float, 3>> sorted = pixels;
    const std::size_t ch_idx = static_cast<std::size_t>(channel);
    std::sort(sorted.begin(), sorted.end(),
              [ch_idx](const std::array<float, 3>& a, const std::array<float, 3>& b) {
                  return a[ch_idx] < b[ch_idx];
              });
    const std::size_t mid = sorted.size() / 2;
    const auto mid_it = sorted.begin() + static_cast<std::ptrdiff_t>(mid);
    std::vector<std::array<float, 3>> left(sorted.begin(), mid_it);
    std::vector<std::array<float, 3>> right(mid_it, sorted.end());
    median_cut(left, depth - 1, out);
    median_cut(right, depth - 1, out);
}

}  // namespace

// ---------------------------------------------------------------------------
ImageProbe probe_image_bytes(const std::uint8_t* data, std::size_t size) {
    ImageProbe probe;
    if (data == nullptr || size == 0) {
        probe.error = "empty image buffer";
        return probe;
    }
    if (size > kMaxImageBytes) {
        probe.error = format_str("image size %zu bytes exceeds the 50 MiB read cap", size);
        return probe;
    }
    // Valid WebP but stb_image has no WebP decoder: fail with an actionable
    // message instead of the generic "unsupported or corrupt" diagnosis.
    if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) {
        probe.code = "webp_unsupported";
        probe.error =
            "WebP decoding is not built into the native binary; convert to PNG/JPEG or pass "
            "include_image=true for inline base64";
        return probe;
    }
    int w = 0, h = 0, comp = 0;
    if (stbi_info_from_memory(data, static_cast<int>(size), &w, &h, &comp) == 0) {
        const char* reason = stbi_failure_reason();
        probe.error = (reason != nullptr && reason[0] != '\0')
                          ? std::string("unsupported or corrupt image (") + reason + ")"
                          : std::string("unsupported or corrupt image");
        return probe;
    }
    if (w <= 0 || h <= 0) {
        probe.error = format_str("invalid image dimensions %dx%d", w, h);
        return probe;
    }
    if (static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > kMaxImagePixels) {
        probe.error = format_str("image dimensions %dx%d exceed the 50 MP pixel guard", w, h);
        return probe;
    }
    probe.ok = true;
    probe.width = w;
    probe.height = h;
    probe.components = comp;
    return probe;
}

std::optional<RgbImage> decode_rgb(const std::uint8_t* data, std::size_t size, std::string* error) {
    const ImageProbe probe = probe_image_bytes(data, size);
    if (!probe.ok) {
        if (error != nullptr) *error = probe.error;
        return std::nullopt;
    }
    int w = 0, h = 0, comp = 0;
    // Decode with alpha so transparent pixels are composited onto white
    // instead of leaking their (undefined) RGB into the statistics.
    stbi_uc* raw = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
    if (raw == nullptr) {
        if (error != nullptr) {
            const char* reason = stbi_failure_reason();
            *error = (reason != nullptr && reason[0] != '\0')
                         ? std::string("image decode failed: ") + reason
                         : std::string("image decode failed");
        }
        return std::nullopt;
    }
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> raw_guard(raw, &stbi_image_free);
    RgbImage out;
    out.width = w;
    out.height = h;
    const std::size_t pixel_count =
        static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h));
    out.pixels.resize(pixel_count * 3u);
    for (std::size_t i = 0; i < pixel_count; ++i) {
        const unsigned a = raw[4 * i + 3];
        const unsigned r = raw[4 * i];
        const unsigned g = raw[4 * i + 1];
        const unsigned b = raw[4 * i + 2];
        if (a == 255u) {
            out.pixels[3 * i] = static_cast<std::uint8_t>(r);
            out.pixels[3 * i + 1] = static_cast<std::uint8_t>(g);
            out.pixels[3 * i + 2] = static_cast<std::uint8_t>(b);
        } else if (a == 0u) {
            out.pixels[3 * i] = 255u;
            out.pixels[3 * i + 1] = 255u;
            out.pixels[3 * i + 2] = 255u;
        } else {
            // Standard alpha-over onto white: (fg*a + 255*(255-a)) / 255.
            out.pixels[3 * i] = static_cast<std::uint8_t>((r * a + 255u * (255u - a)) / 255u);
            out.pixels[3 * i + 1] = static_cast<std::uint8_t>((g * a + 255u * (255u - a)) / 255u);
            out.pixels[3 * i + 2] = static_cast<std::uint8_t>((b * a + 255u * (255u - a)) / 255u);
        }
    }
    if (!out.valid()) {
        if (error != nullptr) *error = "decoded image has invalid dimensions";
        return std::nullopt;
    }
    return out;
}

RgbImage resize_rgb(const RgbImage& source, int new_width, int new_height) {
    RgbImage out;
    if (!source.valid() || new_width <= 0 || new_height <= 0) return out;
    if (new_width == source.width && new_height == source.height) return source;
    out.width = new_width;
    out.height = new_height;
    out.pixels.resize(static_cast<std::size_t>(new_width) * static_cast<std::size_t>(new_height) *
                      3u);
    unsigned char* ok = stbir_resize_uint8_linear(
        source.pixels.data(), source.width, source.height, 0, out.pixels.data(), new_width,
        new_height, 0, STBIR_RGB);
    if (ok == nullptr) return RgbImage{};
    return out;
}

bool encode_jpeg(const RgbImage& image, int quality, std::vector<std::uint8_t>& out_jpeg) {
    out_jpeg.clear();
    if (!image.valid()) return false;
    const int q = std::clamp(quality, 1, 100);
    const int written = stbi_write_jpg_to_func(&jpeg_sink, &out_jpeg, image.width, image.height, 3,
                                               image.pixels.data(), q);
    return written != 0;
}

// ---------------------------------------------------------------------------
SsaResult analyze_ssa_v3(const std::uint8_t* data, std::size_t size, const SsaOptions& options) {
    std::string decode_error;
    std::optional<RgbImage> decoded = decode_rgb(data, size, &decode_error);
    if (!decoded) {
        SsaResult failed;
        failed.error = decode_error.empty() ? std::string("failed to decode image") : decode_error;
        return failed;
    }
    return analyze_ssa_v3(*decoded, options);
}

SsaResult analyze_ssa_v3(const RgbImage& original, const SsaOptions& options) {
    SsaResult result;
    if (!original.valid()) {
        result.error = "decoded image has invalid dimensions";
        return result;
    }
    result.original_width = original.width;
    result.original_height = original.height;
    const std::uint64_t src_pixels = static_cast<std::uint64_t>(original.width) *
                                     static_cast<std::uint64_t>(original.height);
    const std::string detail = resolve_detail(options.detail, options.file_size, src_pixels);
    result.resolved_detail = detail;

    // Downscale only: fit width <= 640 and height <= 4096, never upscale a
    // source that is already smaller than the target.
    double scale = 1.0;
    if (original.width > 640) {
        scale = std::min(scale, 640.0 / static_cast<double>(original.width));
    }
    if (static_cast<double>(original.height) * scale > 4096.0) {
        scale = 4096.0 / static_cast<double>(original.height);
    }
    const long long target_w = std::max(1LL, std::llround(static_cast<double>(original.width) * scale));
    const long long target_h = std::max(1LL, std::llround(static_cast<double>(original.height) * scale));
    const int target_w_i = static_cast<int>(std::min<long long>(target_w, 4096));
    const int target_h_i = static_cast<int>(std::min<long long>(target_h, 4096));

    RgbImage scaled;
    const RgbImage* analysis = &original;
    if (original.width != target_w_i || original.height != target_h_i) {
        scaled = resize_rgb(original, target_w_i, target_h_i);
        if (!scaled.valid()) {
            result.error = "image resize failed";
            return result;
        }
        analysis = &scaled;
    }

    const RgbImage& img = *analysis;
    const int w = img.width;
    const int h = img.height;
    result.analysis_width = w;
    result.analysis_height = h;
    const std::uint8_t* rgb = img.pixels.data();
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);

    std::vector<std::uint8_t> gray(n);
    std::vector<std::uint8_t> hue(n);
    std::vector<std::uint8_t> sat(n);
    std::vector<std::uint8_t> val(n);
    for (std::size_t i = 0; i < n; ++i) {
        const int r = rgb[3 * i];
        const int g = rgb[3 * i + 1];
        const int b = rgb[3 * i + 2];
        gray[i] = static_cast<std::uint8_t>((77 * r + 150 * g + 29 * b) >> 8);
        const HsvValues hsv = rgb_to_hsv(r, g, b);
        hue[i] = static_cast<std::uint8_t>(hsv.h);
        sat[i] = static_cast<std::uint8_t>(hsv.s);
        val[i] = static_cast<std::uint8_t>(hsv.v);
    }

    std::string md;
    md += "### SYSTEM_VISION_REPORT_V3\n";
    if (!options.file_name.empty()) md += "- File: " + options.file_name + "\n";
    md += format_str("- Original Resolution: %dx%d (%.1fMP)\n", original.width, original.height,
                     static_cast<double>(src_pixels) / 1e6);
    md += format_str("- Analysis Scaled: %dx%d\n", w, h);
    md += format_str("- Detail: %s\n", detail.c_str());

    std::vector<float> lap(n);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x);
            const int c = gray[idx];
            const int u = gray[y > 0 ? idx - static_cast<std::size_t>(w) : idx];
            const int d = gray[y + 1 < h ? idx + static_cast<std::size_t>(w) : idx];
            const int l = gray[x > 0 ? idx - 1 : idx];
            const int rr = gray[x + 1 < w ? idx + 1 : idx];
            lap[idx] = static_cast<float>(4 * c - u - d - l - rr);
        }
    }

    // 8x8 HSV/Laplacian spatial grid
    constexpr int g = 8;
    constexpr double kPi = 3.14159265358979323846;
    const int cw = std::max(1, w / g);
    const int ch = std::max(1, h / g);
    std::array<std::array<std::string, g>, g> grid_labels;
    double cell_mean[g][g][3] = {};
    bool cell_valid[g][g] = {};
    for (int gr = 0; gr < g; ++gr) {
        for (int gc = 0; gc < g; ++gc) {
            const int x1 = gc * cw;
            // The last column/row absorbs the remainder pixels so every pixel
            // is covered by the grid.
            const int x2 = (gc == g - 1) ? w : std::min(w, x1 + cw);
            const int y1 = gr * ch;
            const int y2 = (gr == g - 1) ? h : std::min(h, y1 + ch);
            if (x1 >= x2 || y1 >= y2) {
                grid_labels[static_cast<std::size_t>(gr)][static_cast<std::size_t>(gc)] = "Black(S)";
                continue;
            }
            double sum_v = 0.0, sum_s = 0.0, sum_l = 0.0, sum_l2 = 0.0;
            double sum_h_sin = 0.0, sum_h_cos = 0.0, sum_h_weight = 0.0;
            double sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
            std::uint64_t cnt = 0;
            for (int y = y1; y < y2; ++y) {
                for (int x = x1; x < x2; ++x) {
                    const std::size_t idx =
                        static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                        static_cast<std::size_t>(x);
                    sum_v += val[idx];
                    sum_s += sat[idx];
                    if (sat[idx] > 0) {
                        // Circular hue mean: hue is an angle, so accumulate
                        // unit vectors weighted by saturation.
                        const double theta = static_cast<double>(hue[idx]) * (kPi / 90.0);
                        const double weight = sat[idx];
                        sum_h_sin += std::sin(theta) * weight;
                        sum_h_cos += std::cos(theta) * weight;
                        sum_h_weight += weight;
                    }
                    const double lv = lap[idx];
                    sum_l += lv;
                    sum_l2 += lv * lv;
                    sum_r += rgb[3 * idx];
                    sum_g += rgb[3 * idx + 1];
                    sum_b += rgb[3 * idx + 2];
                    ++cnt;
                }
            }
            const double inv = 1.0 / static_cast<double>(cnt);
            const double avg_v = sum_v * inv;
            double avg_h = 0.0;
            if (sum_h_weight > 0.0) {
                double angle = std::atan2(sum_h_sin, sum_h_cos) * (180.0 / kPi);
                if (angle < 0.0) angle += 360.0;
                avg_h = angle / 2.0;  // back to the 0..179 OpenCV hue scale
            }
            const double avg_s = sum_s * inv;
            double lap_var = sum_l2 * inv - (sum_l * inv) * (sum_l * inv);
            if (lap_var < 0.0) lap_var = 0.0;
            const char* tex = lap_var > 350.0 ? "R" : "S";
            const char* col = "Black";
            if (avg_v >= 40.0) {
                if (avg_s < 30.0) {
                    col = avg_v > 200.0 ? "White" : "Gray";
                } else if (avg_h < 10.0 || avg_h > 170.0) col = "Red";
                else if (avg_h < 25.0) col = "Orange";
                else if (avg_h < 35.0) col = "Yellow";
                else if (avg_h < 85.0) col = "Green";
                else if (avg_h < 130.0) col = "Blue";
                else col = "Purple";
            }
            grid_labels[static_cast<std::size_t>(gr)][static_cast<std::size_t>(gc)] =
                std::string(col) + "(" + tex + ")";
            cell_mean[gr][gc][0] = sum_r * inv;
            cell_mean[gr][gc][1] = sum_g * inv;
            cell_mean[gr][gc][2] = sum_b * inv;
            cell_valid[gr][gc] = true;
        }
    }
    md += "\n### 8x8 Grid\n";
    md += "| Y\\X | X0 | X1 | X2 | X3 | X4 | X5 | X6 | X7 |\n";
    md += "|---|---|---|---|---|---|---|---|---|\n";
    for (int gr = 0; gr < g; ++gr) {
        md += format_str("| Y%d |", gr);
        for (int gc = 0; gc < g; ++gc) {
            md += " " + grid_labels[static_cast<std::size_t>(gr)][static_cast<std::size_t>(gc)] +
                  " |";
        }
        md += "\n";
    }

    // Foreground: outer-10% border background model + Otsu + 4-connected components
    double fg_pct = 0.0;
    bool have_object = false;
    int obj_w = 0, obj_h = 0;
    double obj_cx = 0.0, obj_cy = 0.0;
    {
        const int margin_x = std::max(1, w / 10);
        const int margin_y = std::max(1, h / 10);
        double bg_r = 0.0, bg_g = 0.0, bg_b = 0.0;
        std::uint64_t bg_count = 0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (x >= margin_x && x < w - margin_x && y >= margin_y &&
                    y < h - margin_y) {
                    continue;
                }
                const std::size_t idx = static_cast<std::size_t>(y) *
                                        static_cast<std::size_t>(w) +
                                        static_cast<std::size_t>(x);
                bg_r += rgb[3 * idx];
                bg_g += rgb[3 * idx + 1];
                bg_b += rgb[3 * idx + 2];
                ++bg_count;
            }
        }
        if (bg_count > 0) {
            const double inv_bg = 1.0 / static_cast<double>(bg_count);
            bg_r *= inv_bg;
            bg_g *= inv_bg;
            bg_b *= inv_bg;
            std::vector<std::uint8_t> dist(n, 0);
            std::vector<std::uint32_t> hist(256, 0);
            for (std::size_t i = 0; i < n; ++i) {
                const double d = (std::fabs(static_cast<double>(rgb[3 * i]) - bg_r) +
                                  std::fabs(static_cast<double>(rgb[3 * i + 1]) - bg_g) +
                                  std::fabs(static_cast<double>(rgb[3 * i + 2]) - bg_b)) /
                                 3.0;
                int di = static_cast<int>(d + 0.5);
                if (di < 0) di = 0;
                if (di > 255) di = 255;
                dist[i] = static_cast<std::uint8_t>(di);
                ++hist[static_cast<std::size_t>(di)];
            }
            const int otsu = otsu_threshold(hist, static_cast<std::uint64_t>(n));
            const int threshold = std::max(otsu, 8);
            std::vector<std::uint8_t> visited(n, 0);
            std::vector<int> stack;
            stack.reserve(1024);
            std::uint64_t total_fg = 0;
            std::uint64_t best_area = 0;
            int best_minx = 0, best_maxx = 0, best_miny = 0, best_maxy = 0;
            const int n_int = static_cast<int>(n);
            for (int start = 0; start < n_int; ++start) {
                const std::size_t si = static_cast<std::size_t>(start);
                if (visited[si] != 0 || dist[si] <= threshold) continue;
                visited[si] = 1;
                stack.clear();
                stack.push_back(start);
                std::uint64_t area = 0;
                int minx = start % w, maxx = minx, miny = start / w, maxy = miny;
                while (!stack.empty()) {
                    const int cur = stack.back();
                    stack.pop_back();
                    ++area;
                    const int x = cur % w;
                    const int y = cur / w;
                    if (x < minx) minx = x;
                    if (x > maxx) maxx = x;
                    if (y < miny) miny = y;
                    if (y > maxy) maxy = y;
                    auto push = [&](int nx, int ny) {
                        const std::size_t ni = static_cast<std::size_t>(ny) *
                                               static_cast<std::size_t>(w) +
                                               static_cast<std::size_t>(nx);
                        if (visited[ni] == 0 && dist[ni] > threshold) {
                            visited[ni] = 1;
                            stack.push_back(static_cast<int>(ni));
                        }
                    };
                    if (x > 0) push(x - 1, y);
                    if (x + 1 < w) push(x + 1, y);
                    if (y > 0) push(x, y - 1);
                    if (y + 1 < h) push(x, y + 1);
                }
                total_fg += area;
                if (area > best_area) {
                    best_area = area;
                    best_minx = minx;
                    best_maxx = maxx;
                    best_miny = miny;
                    best_maxy = maxy;
                }
            }
            fg_pct = 100.0 * static_cast<double>(total_fg) / static_cast<double>(n);
            if (best_area * 1000ULL >= static_cast<std::uint64_t>(n)) {
                have_object = true;
                obj_w = best_maxx - best_minx + 1;
                obj_h = best_maxy - best_miny + 1;
                obj_cx = (static_cast<double>(best_minx) + static_cast<double>(best_maxx) + 1.0) / 2.0;
                obj_cy = (static_cast<double>(best_miny) + static_cast<double>(best_maxy) + 1.0) / 2.0;
            }
        }
    }
    result.foreground_percent = fg_pct;

    if (have_object) {
        const double orig_scale = static_cast<double>(original.width) / static_cast<double>(w);
        const int ow = static_cast<int>(std::llround(static_cast<double>(obj_w) * orig_scale));
        const int oh = static_cast<int>(std::llround(static_cast<double>(obj_h) * orig_scale));
        const char* v_pos =
            obj_cy < static_cast<double>(h) / 3.0
                ? "top"
                : (obj_cy > 2.0 * static_cast<double>(h) / 3.0 ? "bottom" : "center");
        const char* h_pos =
            obj_cx < static_cast<double>(w) / 3.0
                ? "left"
                : (obj_cx > 2.0 * static_cast<double>(w) / 3.0 ? "right" : "center");
        const double aspect =
            obj_h > 0 ? static_cast<double>(obj_w) / static_cast<double>(obj_h) : 0.0;
        const char* shape =
            aspect > 1.5 ? "horizontal/wide" : (aspect < 0.66 ? "vertical/tall" : "near-square");
        md += "\n### Object Detection\n";
        md += format_str("- Foreground: %.0f%% of image\n", fg_pct);
        md += format_str("- Main object: %dx%dpx at (%s,%s), shape=%s\n", ow, oh, h_pos, v_pos,
                         shape);
        md += format_str("- Position: center=%.0f%%H,%.0f%%V\n", obj_cx / w * 100.0,
                         obj_cy / h * 100.0);
    } else {
        md += "\n### Object Detection\n- No distinct foreground object detected.\n";
    }

    // k-means++ (k=4) dominant colors
    struct ColorShare {
        std::string name;
        double percent = 0.0;
        int r = 0, g = 0, b = 0;
    };
    struct Centroid {
        double r = 0.0, g = 0.0, b = 0.0;
    };
    std::vector<ColorShare> shares;
    {
        constexpr std::size_t kSampleCap = 20000;
        constexpr int k = 4;
        const std::size_t step = std::max<std::size_t>(1, n / kSampleCap);
        std::vector<std::array<double, 3>> samples;
        samples.reserve(std::min<std::size_t>(n, kSampleCap + 1));
        for (std::size_t i = 0; i < n; i += step) {
            samples.push_back({static_cast<double>(rgb[3 * i]),
                               static_cast<double>(rgb[3 * i + 1]),
                               static_cast<double>(rgb[3 * i + 2])});
        }
        const std::size_t sample_count = samples.size();
        if (sample_count > 0) {
            auto dist2 = [](const std::array<double, 3>& p, const Centroid& c) {
                const double dr = p[0] - c.r;
                const double dg = p[1] - c.g;
                const double db = p[2] - c.b;
                return dr * dr + dg * dg + db * db;
            };
            std::array<Centroid, k> centers{};
            std::mt19937 rng(0x56A3C7u);
            const auto& p0 = samples[rng() % sample_count];
            centers[0] = Centroid{p0[0], p0[1], p0[2]};
            for (int c = 1; c < k; ++c) {
                std::vector<double> d2(sample_count, 0.0);
                double total = 0.0;
                for (std::size_t i = 0; i < sample_count; ++i) {
                    double best = std::numeric_limits<double>::max();
                    for (int j = 0; j < c; ++j) {
                        best = std::min(best, dist2(samples[i], centers[static_cast<std::size_t>(j)]));
                    }
                    d2[i] = best;
                    total += best;
                }
                std::size_t chosen = rng() % sample_count;
                if (total > 0.0) {
                    const double target =
                        (static_cast<double>(rng() % 1000000u) / 1000000.0) * total;
                    double acc = 0.0;
                    for (std::size_t i = 0; i < sample_count; ++i) {
                        acc += d2[i];
                        if (acc >= target) {
                            chosen = i;
                            break;
                        }
                    }
                }
                const auto& pk = samples[chosen];
                centers[static_cast<std::size_t>(c)] = Centroid{pk[0], pk[1], pk[2]};
            }
            std::vector<int> assign(sample_count, -1);
            for (int iter = 0; iter < 10; ++iter) {
                bool changed = false;
                for (std::size_t i = 0; i < sample_count; ++i) {
                    int best = 0;
                    double best_d = dist2(samples[i], centers[0]);
                    for (int j = 1; j < k; ++j) {
                        const double d =
                            dist2(samples[i], centers[static_cast<std::size_t>(j)]);
                        if (d < best_d) {
                            best_d = d;
                            best = j;
                        }
                    }
                    if (assign[i] != best) {
                        assign[i] = best;
                        changed = true;
                    }
                }
                std::array<double, k> sr{}, sg{}, sb{};
                std::array<std::uint64_t, k> cnt{};
                for (std::size_t i = 0; i < sample_count; ++i) {
                    const std::size_t c = static_cast<std::size_t>(assign[i]);
                    sr[c] += samples[i][0];
                    sg[c] += samples[i][1];
                    sb[c] += samples[i][2];
                    ++cnt[c];
                }
                for (int c = 0; c < k; ++c) {
                    const std::size_t ci = static_cast<std::size_t>(c);
                    if (cnt[ci] > 0) {
                        const double inv_c = 1.0 / static_cast<double>(cnt[ci]);
                        centers[ci] = Centroid{sr[ci] * inv_c, sg[ci] * inv_c, sb[ci] * inv_c};
                    }
                }
                if (!changed) break;
            }
            std::array<std::uint64_t, k> counts{};
            for (std::size_t i = 0; i < n; ++i) {
                const std::array<double, 3> p{static_cast<double>(rgb[3 * i]),
                                              static_cast<double>(rgb[3 * i + 1]),
                                              static_cast<double>(rgb[3 * i + 2])};
                int best = 0;
                double best_d = dist2(p, centers[0]);
                for (int j = 1; j < k; ++j) {
                    const double d = dist2(p, centers[static_cast<std::size_t>(j)]);
                    if (d < best_d) {
                        best_d = d;
                        best = j;
                    }
                }
                ++counts[static_cast<std::size_t>(best)];
            }
            for (int c = 0; c < k; ++c) {
                const Centroid& ct = centers[static_cast<std::size_t>(c)];
                ColorShare cs;
                cs.r = std::clamp(static_cast<int>(std::llround(ct.r)), 0, 255);
                cs.g = std::clamp(static_cast<int>(std::llround(ct.g)), 0, 255);
                cs.b = std::clamp(static_cast<int>(std::llround(ct.b)), 0, 255);
                cs.name = color_name(cs.r, cs.g, cs.b);
                cs.percent = 100.0 * static_cast<double>(counts[static_cast<std::size_t>(c)]) /
                             static_cast<double>(n);
                shares.push_back(std::move(cs));
            }
            std::sort(shares.begin(), shares.end(),
                      [](const ColorShare& a, const ColorShare& b) {
                          return a.percent > b.percent;
                      });
        }
    }
    result.dominant_colors.clear();
    for (const ColorShare& cs : shares) {
        DominantColor dc;
        dc.name = cs.name;
        dc.percent = cs.percent;
        dc.r = cs.r;
        dc.g = cs.g;
        dc.b = cs.b;
        result.dominant_colors.push_back(std::move(dc));
    }
    md += "\n### Color Composition\n";
    for (const ColorShare& cs : shares) {
        const int bars = static_cast<int>(cs.percent / 2.5);
        const std::string bar(bars > 0 ? static_cast<std::size_t>(bars) : 0u, '#');
        md += format_str("- %s: %.0f%% %s\n", cs.name.c_str(), cs.percent, bar.c_str());
    }

    if (detail == "high") {
        constexpr std::size_t kMcCap = 10000;
        const std::size_t mc_step = std::max<std::size_t>(1, n / kMcCap);
        std::vector<std::array<float, 3>> mpix;
        mpix.reserve(std::min<std::size_t>(n, kMcCap));
        for (std::size_t i = 0; i < n && mpix.size() < kMcCap; i += mc_step) {
            mpix.push_back({static_cast<float>(rgb[3 * i]),
                            static_cast<float>(rgb[3 * i + 1]),
                            static_cast<float>(rgb[3 * i + 2])});
        }
        std::vector<MedianBucket> boxes;
        median_cut(mpix, 4, boxes);
        // Dominant colors first: buckets sorted by pixel count descending.
        std::stable_sort(boxes.begin(), boxes.end(),
                         [](const MedianBucket& a, const MedianBucket& b) {
                             return a.count > b.count;
                         });
        md += "\n### Dominant Colors (Median Cut)\n";
        const std::size_t show = std::min<std::size_t>(boxes.size(), 4);
        const double denom = mpix.empty() ? 1.0 : static_cast<double>(mpix.size());
        for (std::size_t i = 0; i < show; ++i) {
            const int mr = std::clamp(static_cast<int>(std::llround(boxes[i].r)), 0, 255);
            const int mg = std::clamp(static_cast<int>(std::llround(boxes[i].g)), 0, 255);
            const int mb = std::clamp(static_cast<int>(std::llround(boxes[i].b)), 0, 255);
            md += format_str("- %s (%d,%d,%d) %.0f%%\n", color_name(mr, mg, mb).c_str(), mr, mg,
                             mb,
                             100.0 * static_cast<double>(boxes[i].count) / denom);
        }
    }

    // LBP (P=8, R=1) texture histogram with uniform-pattern percentage
    std::string texture_type = "unknown";
    if (w >= 3 && h >= 3) {
        static const int kDx[8] = {-1, 0, 1, 1, 1, 0, -1, -1};
        static const int kDy[8] = {-1, -1, -1, 0, 1, 1, 1, 0};
        bool uniform_lut[256];
        for (int code = 0; code < 256; ++code) {
            int transitions = 0;
            for (int bit = 0; bit < 8; ++bit) {
                const int b0 = (code >> bit) & 1;
                const int b1 = (code >> ((bit + 1) & 7)) & 1;
                if (b0 != b1) ++transitions;
            }
            uniform_lut[code] = transitions <= 2;
        }
        std::uint64_t lbp_total = 0;
        std::uint64_t lbp_uniform = 0;
        for (int y = 1; y + 1 < h; ++y) {
            for (int x = 1; x + 1 < w; ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) *
                                        static_cast<std::size_t>(w) +
                                        static_cast<std::size_t>(x);
                const int center = gray[idx];
                int code = 0;
                for (int k2 = 0; k2 < 8; ++k2) {
                    const std::size_t ni =
                        static_cast<std::size_t>(y + kDy[k2]) * static_cast<std::size_t>(w) +
                        static_cast<std::size_t>(x + kDx[k2]);
                    if (gray[ni] >= center) code |= (1 << k2);
                }
                ++lbp_total;
                if (uniform_lut[code]) ++lbp_uniform;
            }
        }
        if (lbp_total > 0) {
            const double uniform_pct =
                100.0 * static_cast<double>(lbp_uniform) / static_cast<double>(lbp_total);
            if (uniform_pct > 70.0) texture_type = "Very uniform (solid/smooth)";
            else if (uniform_pct > 40.0) texture_type = "Moderately textured";
            else if (uniform_pct > 20.0) texture_type = "Highly textured (complex)";
            else texture_type = "Extremely detailed";
            md += "\n### Texture Analysis (LBP)\n";
            md += format_str("- Uniformity: %.0f%% - %s\n", uniform_pct, texture_type.c_str());
        }
    }
    result.texture_type = texture_type;

    // 64x64 saliency centroid
    double salient_pct = 0.0;
    std::string focus_h = "center";
    std::string focus_v = "center";
    bool have_focus = false;
    {
        constexpr int sw = 64;
        constexpr int sh = 64;
        double global_mean = 0.0;
        {
            double total_sum = 0.0;
            for (std::size_t i = 0; i < n; ++i) total_sum += gray[i];
            global_mean = total_sum / static_cast<double>(n);
        }
        std::vector<double> cells(static_cast<std::size_t>(sw) * sh, 0.0);
        for (int sy = 0; sy < sh; ++sy) {
            int y1 = sy * h / sh;
            int y2 = (sy + 1) * h / sh;
            if (y2 <= y1) y2 = y1 + 1;
            if (y2 > h) y2 = h;
            if (y1 >= h) y1 = h - 1;
            for (int sx = 0; sx < sw; ++sx) {
                int x1 = sx * w / sw;
                int x2 = (sx + 1) * w / sw;
                if (x2 <= x1) x2 = x1 + 1;
                if (x2 > w) x2 = w;
                if (x1 >= w) x1 = w - 1;
                double sum = 0.0;
                int cnt = 0;
                for (int y = y1; y < y2; ++y) {
                    for (int x = x1; x < x2; ++x) {
                        sum += gray[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)];
                        ++cnt;
                    }
                }
                const double mean = cnt > 0 ? sum / static_cast<double>(cnt) : 0.0;
                cells[static_cast<std::size_t>(sy) * sw + static_cast<std::size_t>(sx)] =
                    std::fabs(mean - global_mean);
            }
        }
        std::vector<std::uint32_t> hist(256, 0);
        std::vector<std::uint8_t> dev(cells.size(), 0);
        for (std::size_t i = 0; i < cells.size(); ++i) {
            int d = static_cast<int>(cells[i] + 0.5);
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            dev[i] = static_cast<std::uint8_t>(d);
            ++hist[static_cast<std::size_t>(d)];
        }
        const int t = otsu_threshold(hist, static_cast<std::uint64_t>(cells.size()));
        const int threshold = std::max(t, 8);
        std::uint64_t salient = 0;
        double sx_sum = 0.0, sy_sum = 0.0;
        for (int sy = 0; sy < sh; ++sy) {
            for (int sx = 0; sx < sw; ++sx) {
                const std::size_t ci =
                    static_cast<std::size_t>(sy) * sw + static_cast<std::size_t>(sx);
                if (dev[ci] > threshold) {
                    ++salient;
                    sx_sum += static_cast<double>(sx) + 0.5;
                    sy_sum += static_cast<double>(sy) + 0.5;
                }
            }
        }
        if (salient > 0) {
            have_focus = true;
            salient_pct =
                100.0 * static_cast<double>(salient) / static_cast<double>(cells.size());
            const double cx = sx_sum / static_cast<double>(salient) / sw * w;
            const double cy = sy_sum / static_cast<double>(salient) / sh * h;
            focus_h = cx < static_cast<double>(w) / 3.0
                          ? "left"
                          : (cx > 2.0 * static_cast<double>(w) / 3.0 ? "right" : "center");
            focus_v = cy < static_cast<double>(h) / 3.0
                          ? "top"
                          : (cy > 2.0 * static_cast<double>(h) / 3.0 ? "bottom" : "center");
            md += "\n### Visual Saliency\n";
            md += format_str("- Salient area: %.0f%% of image\n", salient_pct);
            md += format_str("- Focus: (%s,%s)\n", focus_h.c_str(), focus_v.c_str());
        }
    }

    // Spatial uniformity between horizontally adjacent grid cells
    std::string scene_type;
    {
        double sum = 0.0;
        int pairs = 0;
        for (int gr = 0; gr < g; ++gr) {
            for (int gc = 0; gc + 1 < g; ++gc) {
                if (!cell_valid[gr][gc] || !cell_valid[gr][gc + 1]) continue;
                const double diff = (std::fabs(cell_mean[gr][gc][0] - cell_mean[gr][gc + 1][0]) +
                                     std::fabs(cell_mean[gr][gc][1] - cell_mean[gr][gc + 1][1]) +
                                     std::fabs(cell_mean[gr][gc][2] - cell_mean[gr][gc + 1][2])) /
                                    3.0;
                sum += 1.0 - std::min(1.0, diff / 255.0);
                ++pairs;
            }
        }
        if (pairs > 0) {
            const double similarity = sum / static_cast<double>(pairs);
            if (similarity > 0.7) scene_type = "Very uniform/repetitive";
            else if (similarity > 0.4) scene_type = "Moderately varied";
            else scene_type = "Highly varied/dynamic";
            md += "\n### Spatial Uniformity\n";
            md += format_str("- Grid similarity: %.2f - %s\n", similarity, scene_type.c_str());
        }
    }

    if (detail == "high") {
        std::uint64_t edges = 0;
        std::uint64_t edge_total = 0;
        for (int y = 1; y + 1 < h; ++y) {
            for (int x = 1; x + 1 < w; ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) *
                                        static_cast<std::size_t>(w) +
                                        static_cast<std::size_t>(x);
                const int gx = static_cast<int>(gray[idx + 1]) -
                               static_cast<int>(gray[idx - 1]);
                const int gy = static_cast<int>(gray[idx + static_cast<std::size_t>(w)]) -
                               static_cast<int>(gray[idx - static_cast<std::size_t>(w)]);
                if (gx * gx + gy * gy > 2500) ++edges;
                ++edge_total;
            }
        }
        if (edge_total > 0) {
            const double edge_pct =
                100.0 * static_cast<double>(edges) / static_cast<double>(edge_total);
            md += "\n### Edge Analysis\n";
            md += format_str("- Edge density: %.1f%%\n", edge_pct);
            if (edge_pct < 1.0) md += "- Very few edges (mostly solid colors/gradients)\n";
            else if (edge_pct < 5.0) md += "- Moderate edges (some structure)\n";
            else md += "- Rich edge detail (complex scene)\n";
        }

        double mean_v = 0.0, mean_s = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            mean_v += val[i];
            mean_s += sat[i];
        }
        const double inv_n = 1.0 / static_cast<double>(n);
        mean_v *= inv_n;
        mean_s *= inv_n;
        double var_v = 0.0, var_s = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double dv = static_cast<double>(val[i]) - mean_v;
            const double ds = static_cast<double>(sat[i]) - mean_s;
            var_v += dv * dv;
            var_s += ds * ds;
        }
        // Circular hue mean over saturated pixels: red at 355 deg and 5 deg
        // must average to ~0 deg, not to cyan at 180 deg.
        double hue_sin = 0.0, hue_cos = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            if (sat[i] == 0) continue;
            const double theta = static_cast<double>(hue[i]) * (kPi / 90.0);
            const double weight = sat[i];
            hue_sin += std::sin(theta) * weight;
            hue_cos += std::cos(theta) * weight;
        }
        double mean_hue = 0.0;
        if (hue_sin != 0.0 || hue_cos != 0.0) {
            mean_hue = std::atan2(hue_sin, hue_cos) * (180.0 / kPi);
            if (mean_hue < 0.0) mean_hue += 360.0;
        }
        md += "\n### Luminance & Saturation\n";
        md += format_str("- Brightness: mean=%.0f, std=%.0f\n", mean_v,
                         std::sqrt(var_v * inv_n));
        md += format_str("- Saturation: mean=%.0f, std=%.0f\n", mean_s,
                         std::sqrt(var_s * inv_n));
        md += format_str("- Mean hue: %.1f deg (circular)\n", mean_hue);
        if (mean_v > 180.0) md += "- Overall: Bright image\n";
        else if (mean_v < 60.0) md += "- Overall: Dark image\n";
        else md += "- Overall: Normal brightness\n";

        std::array<std::uint64_t, 256> hr{}, hg{}, hb{};
        for (std::size_t i = 0; i < n; ++i) {
            ++hr[rgb[3 * i]];
            ++hg[rgb[3 * i + 1]];
            ++hb[rgb[3 * i + 2]];
        }
        int pr = 0, pg = 0, pb = 0;
        for (int i = 1; i < 256; ++i) {
            const std::size_t si = static_cast<std::size_t>(i);
            if (hr[si] > hr[static_cast<std::size_t>(pr)]) pr = i;
            if (hg[si] > hg[static_cast<std::size_t>(pg)]) pg = i;
            if (hb[si] > hb[static_cast<std::size_t>(pb)]) pb = i;
        }
        md += "\n### Histogram Peaks\n";
        md += format_str("- Red peak: %d, Green peak: %d, Blue peak: %d\n", pr, pg, pb);
    }

    md += "\n### AI Spatial Inference\n";
    if (!shares.empty()) {
        md += format_str("- Dominant color: %s (%.0f%%)\n", shares[0].name.c_str(),
                         shares[0].percent);
    }
    if (have_focus && salient_pct > 5.0) {
        md += format_str("- Visual focus: %.0f%% area at (%s,%s)\n", salient_pct,
                         focus_h.c_str(), focus_v.c_str());
    }
    if (fg_pct > 5.0) md += format_str("- Object occupies: %.0f%% of frame\n", fg_pct);
    if (!scene_type.empty()) md += "- Scene type: " + scene_type + "\n";

    result.ok = true;
    result.markdown = std::move(md);
    return result;
}

}  // namespace vibezoo::vision
