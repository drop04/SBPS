#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <vector>

namespace sbps {
using Bytes = std::vector<std::uint8_t>;

// Interleaved gray, gray-alpha, RGB or RGBA. 16-bit samples are big-endian.
struct Image {
    int width = 0, height = 0, channels = 3, depth = 8;
    Bytes data;
    int stride() const { return channels * (depth / 8); }
    std::size_t byteCount() const;
    void validate() const;
    bool operator==(const Image &other) const;
};

enum class Mode : std::uint8_t { Fast, Balanced, Saliency, Best };
struct Options {
    Mode mode = Mode::Fast;
    unsigned threads = 1;
    bool progressive = false;
    // Encoder-only saliency settings. The decoder reads the resulting map.
    float high = 0.65f, medium = 0.30f;
    int segmentationClasses = 5, maxIterations = 15;
};

struct Stats {
    std::size_t tiles = 0, stored = 0, adaptive = 0, tiered = 0;
    std::size_t mapBytes = 0, payloadBytes = 0;
    double tierBits[3]{};
};

Image loadImage(const std::filesystem::path &path);
void savePNG(const std::filesystem::path &path, const Image &image);
void encode(const Image &image, std::ostream &output, const Options &options = {},
            Stats *stats = nullptr);
Image decode(std::istream &input, unsigned threads = 1);
// Read the reduced image and the first N full-resolution tiles of a progressive file.
Image preview(std::istream &input, unsigned tiles = 0);
} // namespace sbps
