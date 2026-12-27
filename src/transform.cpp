#include "internal.hpp"
#include <cstdlib>

namespace sbps {
std::size_t Image::byteCount() const {
    detail::require(width > 0 && height > 0 && width <= 65535 && height <= 65535 &&
                        uint64_t(width) * height <= (1u << 28),
                    "Invalid image dimensions");
    detail::require(channels >= 1 && channels <= 4 && (depth == 8 || depth == 16),
                    "Unsupported pixel format");
    auto bytes = std::size_t(width) * height * stride();
    detail::require(bytes <= (1u << 30), "Image exceeds 1 GiB sample limit");
    return bytes;
}
void Image::validate() const {
    detail::require(data.size() == byteCount(), "Invalid pixel buffer size");
}
bool Image::operator==(const Image &other) const {
    return width == other.width && height == other.height && channels == other.channels &&
           depth == other.depth && data == other.data;
}
namespace detail {
namespace {
enum Predictor : uint8_t { Med, Left, Top, Gradient, Paeth, Zero, Count };
int predict(const Bytes &plane, int i, int width, int mode) {
    const int a = i % width ? plane[i - 1] : (i >= width ? plane[i - width] : 0);
    const int b = i >= width ? plane[i - width] : a;
    const int c = i >= width && i % width ? plane[i - width - 1] : a;
    int p = a + b - c;
    switch (mode) {
    case Med:
        return std::clamp(p, std::min(a, b), std::max(a, b));
    case Left:
        return a;
    case Top:
        return b;
    case Gradient:
        return p;
    case Paeth: {
        int da = std::abs(p - a), db = std::abs(p - b), dc = std::abs(p - c);
        return da <= db && da <= dc ? a : db <= dc ? b : c;
    }
    default:
        return 0;
    }
}

// Estimate the signed residual code length on a grid. One predictor per block
// is shared across channels, and the MED default needs no side information.
Bytes choose(const Planes &planes, int w, int h) {
    Bytes result;
    for (int y = 0; y < h; y += blockSize)
        for (int x = 0; x < w; x += blockSize) {
            std::array<int, Count> scores{};
            for (const auto &plane : planes)
                for (int row = y; row < std::min(y + blockSize, h); row += 3)
                    for (int col = x; col < std::min(x + blockSize, w); col += 3) {
                        int i = row * w + col;
                        for (int p = 0; p < Count; ++p) {
                            int v = zigzag(plane[i] - predict(plane, i, w, p));
                            while (v) {
                                ++scores[p];
                                v >>= 1;
                            }
                        }
                    }
            auto best = std::min_element(scores.begin(), scores.end());
            result.push_back(static_cast<uint8_t>(best - scores.begin()));
        }
    if (std::all_of(result.begin(), result.end(), [](uint8_t v) { return v == Med; }))
        result.clear();
    return result;
}

// In reverse raster order the neighbours are still original samples. In
// forward order they have already been reconstructed. No second plane needed.
template <bool inverse> void predictPlanes(Residuals &r) {
    int w = r.width, count = w * r.height, cols = (w + blockSize - 1) / blockSize;
    for (auto &plane : r.planes)
        for (int k = 0; k < count; ++k) {
            int i = inverse ? k : count - 1 - k;
            int mode = r.predictors.empty()
                           ? int(Med)
                           : r.predictors[(i / w / blockSize) * cols + i % w / blockSize];
            int prediction = predict(plane, i, w, mode);
            if constexpr (inverse)
                plane[i] = static_cast<uint8_t>(prediction + unzigzag(plane[i]));
            else
                plane[i] = zigzag(plane[i] - prediction);
        }
}
} // namespace

Residuals split(const Image &image) {
    int n = image.width * image.height, stride = image.stride(), step = image.depth / 8;
    Residuals r{image.width, image.height, Planes(stride), {}};
    for (auto &plane : r.planes)
        plane.resize(n);
    for (int i = 0; i < n; ++i) {
        auto p = image.data.data() + i * stride;
        for (int j = 0; j < stride; ++j)
            r.planes[j][i] = p[j];
        if (image.channels >= 3)
            for (int j = 0; j < step; ++j) {
                r.planes[j][i] = p[step + j];
                r.planes[step + j][i] = static_cast<uint8_t>(p[j] - p[step + j]);
                r.planes[2 * step + j][i] = static_cast<uint8_t>(p[2 * step + j] - p[step + j]);
            }
    }
    return r;
}
Residuals transform(const Image &image, bool adaptive) {
    auto r = split(image);
    if (adaptive)
        r.predictors = choose(r.planes, r.width, r.height);
    predictPlanes<false>(r);
    return r;
}

void reconstruct(Residuals &r, Image &image) {
    for (auto p : r.predictors)
        require(p < Count, "Unknown predictor");
    predictPlanes<true>(r);
    int stride = image.stride(), step = image.depth / 8;
    image.data.resize(image.byteCount());
    for (int i = 0; i < r.width * r.height; ++i) {
        auto p = image.data.data() + i * stride;
        for (int j = 0; j < stride; ++j)
            p[j] = r.planes[j][i];
        if (image.channels >= 3)
            for (int j = 0; j < step; ++j) {
                uint8_t green = p[j];
                p[j] = static_cast<uint8_t>(green + p[step + j]);
                p[step + j] = green;
                p[2 * step + j] = static_cast<uint8_t>(green + p[2 * step + j]);
            }
    }
}
} // namespace detail
} // namespace sbps
