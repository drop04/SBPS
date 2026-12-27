#include "internal.hpp"
#include <cmath>

namespace sbps::detail {
// The analysis grid is bounded independently of the source image. The
// progressive base layer uses the same reduction, preserving native samples.
Image reduce(const Image &image, int factor) {
    Image out{(image.width + factor - 1) / factor,
              (image.height + factor - 1) / factor,
              image.channels,
              image.depth,
              {}};
    out.data.resize(out.byteCount());
    int stride = image.stride();
    for (int y = 0; y < out.height; ++y)
        for (int x = 0; x < out.width; ++x) {
            int sx = std::min(x * factor + factor / 2, image.width - 1);
            int sy = std::min(y * factor + factor / 2, image.height - 1);
            std::copy_n(image.data.data() + (sy * image.width + sx) * stride, stride,
                        out.data.data() + (y * out.width + x) * stride);
        }
    return out;
}
namespace {
using Field = std::vector<float>;
struct Sums {
    int w, h;
    std::vector<double> sums;
    Sums(int width, int height, const Field &f) : w(width), h(height), sums((w + 1) * (h + 1)) {
        for (int y = 0; y < h; ++y) {
            double row = 0;
            for (int x = 0; x < w; ++x) {
                row += f[y * w + x];
                sums[(y + 1) * (w + 1) + x + 1] = sums[y * (w + 1) + x + 1] + row;
            }
        }
    }
    float mean(int x, int y, int radius) const {
        int l = std::max(0, x - radius), r = std::min(w, x + radius + 1);
        int t = std::max(0, y - radius), b = std::min(h, y + radius + 1);
        auto at = [&](int col, int row) { return sums[row * (w + 1) + col]; };
        return static_cast<float>((at(r, b) - at(r, t) - at(l, b) + at(l, t)) /
                                  ((r - l) * (b - t)));
    }
};
void normalize(Field &field) {
    float peak = *std::max_element(field.begin(), field.end());
    if (peak > 0)
        for (auto &x : field)
            x /= peak;
}
using Feature = std::array<float, 5>;
Field cluster(const std::vector<Feature> &features, Bytes &labels, const Options &opt) {
    const int groups = opt.segmentationClasses;
    std::vector<Feature> centers(groups);
    for (int k = 0; k < groups; ++k)
        centers[k] = features[k * features.size() / groups];
    // Train on a deterministic sample, then label the whole grid once.
    auto assign = [&](size_t i) {
        float best = 1e10f;
        uint8_t label = 0;
        for (uint8_t k = 0; k < groups; ++k) {
            float d = 0;
            for (int j = 0; j < 5; ++j) {
                float diff = features[i][j] - centers[k][j];
                d += diff * diff;
            }
            if (d < best) {
                best = d;
                label = k;
            }
        }
        return label;
    };
    auto step = std::max<size_t>(1, features.size() / 16384);
    for (int iter = 0; iter < opt.maxIterations; ++iter) {
        std::vector<Feature> sums(groups);
        std::vector<int> counts(groups);
        bool changed = false;
        for (size_t i = 0; i < features.size(); i += step) {
            auto k = assign(i);
            changed |= labels[i] != k;
            labels[i] = k;
            ++counts[k];
            for (int j = 0; j < 5; ++j)
                sums[k][j] += features[i][j];
        }
        for (int k = 0; k < groups; ++k)
            if (counts[k])
                for (int j = 0; j < 5; ++j)
                    centers[k][j] = sums[k][j] / static_cast<float>(counts[k]);
        if (!changed && iter)
            break;
    }
    for (size_t i = 0; i < features.size(); ++i)
        labels[i] = assign(i);
    Field weights(groups);
    for (int k = 0; k < groups; ++k)
        weights[k] = 0.6f * centers[k][3] + 0.4f * centers[k][4];
    auto [lo, hi] = std::minmax_element(weights.begin(), weights.end());
    float base = *lo, range = std::max(1e-6f, *hi - base);
    for (auto &value : weights)
        value = 0.1f + 0.9f * (value - base) / range;
    return weights;
}
} // namespace
Analysis analyze(const Image &image, const Options &opt) {
    require(opt.medium > 0 && opt.medium < opt.high && opt.high <= 1, "Invalid tier thresholds");
    require(opt.segmentationClasses >= 2 && opt.segmentationClasses <= 32 &&
                opt.maxIterations >= 1 && opt.maxIterations <= 100,
            "Invalid clustering settings");
    int scale = (std::max(image.width, image.height) + 511) / 512;
    auto grid = reduce(image, scale);
    int w = grid.width, h = grid.height, n = w * h;
    Image labels{w, h, 1, 8, Bytes(n)}, sal = labels;
    std::vector<Feature> features(n);
    Field luma(n), squared(n), variance(n), edge(n), contrast(n);
    for (int i = 0; i < n; ++i) {
        auto &f = features[i];
        for (int c = 0; c < 3; ++c)
            f[c] = grid.data[i * grid.stride() + (grid.channels >= 3 ? c : 0) * (grid.depth / 8)] /
                   255.f;
        luma[i] = 0.299f * f[0] + 0.587f * f[1] + 0.114f * f[2];
        squared[i] = luma[i] * luma[i];
    }
    Sums sum(w, h, luma), sum2(w, h, squared);
    int radius = std::max(5, std::min(w, h) / 10);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            float mean = sum.mean(x, y, 3);
            variance[i] = std::max(0.f, sum2.mean(x, y, 3) - mean * mean);
            auto at = [&](int dx, int dy) {
                return luma[std::clamp(y + dy, 0, h - 1) * w + std::clamp(x + dx, 0, w - 1)];
            };
            float gx = at(1, -1) - at(-1, -1) + 2 * (at(1, 0) - at(-1, 0)) + at(1, 1) - at(-1, 1);
            float gy = at(-1, 1) - at(-1, -1) + 2 * (at(0, 1) - at(0, -1)) + at(1, 1) - at(1, -1);
            edge[i] = std::sqrt(gx * gx + gy * gy);
            contrast[i] = std::abs(luma[i] - sum.mean(x, y, radius));
        }
    normalize(variance);
    normalize(edge);
    for (int i = 0; i < n; ++i) {
        features[i][3] = variance[i];
        features[i][4] = edge[i];
    }
    auto weights = cluster(features, labels.data, opt);
    // Three constant-time box filters approximate Gaussian smoothing.
    for (int pass = 0; pass < 3; ++pass) {
        Sums blur(w, h, contrast);
        for (int i = 0; i < n; ++i)
            contrast[i] = blur.mean(i % w, i / w, std::max(w, h) / 30);
    }
    normalize(contrast);
    for (int i = 0; i < n; ++i) {
        float dx = ((static_cast<float>(i % w) + 0.5f) / static_cast<float>(w) - 0.5f) * 3.5f;
        float dy = ((static_cast<float>(i / w) + 0.5f) / static_cast<float>(h) - 0.5f) * 3.5f;
        contrast[i] = 0.45f * std::exp(-0.5f * (dx * dx + dy * dy)) + 0.55f * contrast[i];
    }
    normalize(contrast);
    for (int i = 0; i < n; ++i) {
        sal.data[i] = static_cast<uint8_t>(contrast[i] * 255);
        contrast[i] = 0.4f * weights[labels.data[i]] + 0.6f * contrast[i];
        labels.data[i] = static_cast<uint8_t>(labels.data[i] * 255 / (opt.segmentationClasses - 1));
    }
    normalize(contrast);
    Image tiers{image.width, image.height, 1, 8, Bytes(size_t(image.width) * image.height)};
    for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < image.width; ++x) {
            float score = contrast[(y / scale) * w + x / scale];
            tiers.data[y * image.width + x] = score >= opt.high ? 1 : score >= opt.medium ? 2 : 3;
        }
    return {std::move(labels), std::move(sal), std::move(tiers)};
}
} // namespace sbps::detail
