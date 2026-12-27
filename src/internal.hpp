#pragma once
#include "sbps/codec.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace sbps::detail {
inline void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
inline uint8_t zigzag(int delta) {
    int e = static_cast<uint8_t>(delta);
    if (e >= 128)
        e -= 256;
    return static_cast<uint8_t>(e >= 0 ? 2 * e : -2 * e - 1);
}
inline int unzigzag(uint8_t z) {
    return (z & 1) ? -(z / 2) - 1 : z / 2;
}

constexpr int blockSize = 32;
using Planes = std::vector<Bytes>;
struct Residuals {
    int width, height;
    Planes planes;
    Bytes predictors;
};
Residuals split(const Image &image);
Residuals transform(const Image &image, bool adaptive);
void reconstruct(Residuals &residuals, Image &output);
struct Packet {
    Bytes map, payload;
    std::array<double, 3> tierBits{};
};
Packet pack(const Residuals &residuals, const Bytes &tiers, bool stats);
void unpack(const Packet &packet, Residuals &residuals, bool legacyTiered = false,
            Bytes *decodedTiers = nullptr);

struct Analysis {
    Image classes, saliency, tiers;
};
Analysis analyze(const Image &image, const Options &options);
Image reduce(const Image &image, int factor);
#ifdef SBPS_FFMPEG
Image loadPhoto(const std::filesystem::path &path, bool jpeg);
#endif
} // namespace sbps::detail
