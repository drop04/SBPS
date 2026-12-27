#include "range.hpp"
#include <iostream>
#include <random>

using namespace sbps;
using namespace sbps::detail;

int main() {
    std::mt19937 rng(12345);
    Options settings;
    settings.segmentationClasses = 8;
    settings.maxIterations = 2;
    Image flat{13, 7, 1, 8, Bytes(13 * 7)};
    auto flatTiers = analyze(flat, settings).tiers;
    require(flatTiers.data.size() == flat.data.size(), "Analysis dimensions changed");
    for (auto value : flatTiers.data)
        require(value >= 1 && value <= 3, "Invalid analysis tier");
    for (int e = -128; e < 128; ++e)
        require(unzigzag(zigzag(e)) == e, "Zigzag mismatch");
    for (int i = 0; i < 1500; ++i) {
        int w = 1 + int(rng() % 70), h = 1 + int(rng() % 70);
        if (i % 50 == 0) {
            w = 1 + int(rng() % 400);
            h = 1;
        }
        if (i % 50 == 1) {
            h = 1 + int(rng() % 400);
            w = 1;
        }
        Image image{w, h, 1 + i % 4, i % 5 == 0 ? 16 : 8, {}};
        image.data.resize(image.byteCount());
        for (size_t j = 0; j < image.data.size(); ++j) {
            int value = 0;
            switch (i % 7) {
            case 0:
                value = int(rng() % 256);
                break;
            case 1:
                break;
            case 2:
                value = 255;
                break;
            case 3:
                value = (rng() & 1) ? 255 : 0;
                break;
            case 4:
                value = int(j % w) * 255 / std::max(w - 1, 1);
                break;
            case 5:
                value = 125 + int(rng() % 7);
                break;
            default:
                value = int(j * 37 % 256);
            }
            image.data[j] = static_cast<uint8_t>(value);
        }
        auto source = transform(image, i % 2);
        auto inverse = source;
        auto output = image;
        reconstruct(inverse, output);
        require(image == output, "Predictor mismatch");

        Bytes tiers;
        if (i % 4) {
            tiers.resize(w * h);
            for (int j = 0; j < w * h; ++j)
                tiers[j] = static_cast<uint8_t>(i % 4 == 1   ? 1 + rng() % 3
                                                : i % 4 == 2 ? 1 + (j / w / 5 + j % w / 7) % 3
                                                             : 2);
        }
        auto packet = pack(source, tiers, i % 11 == 0);
        Residuals decoded{w, h, Planes(image.stride()), source.predictors};
        Bytes labels;
        unpack(packet, decoded, false, &labels);
        require(labels == tiers && decoded.planes == source.planes, "Entropy coding mismatch");
    }
    for (int i = 0; i < 200; ++i) {
        Bytes bits(1 + rng() % 30000);
        std::bernoulli_distribution sample(i % 5 == 0   ? 0.
                                           : i % 5 == 1 ? 1.
                                                        : double(rng() % 1000) / 1000);
        Range<true> encoder;
        std::array<Model, 3> models{};
        for (size_t j = 0; j < bits.size(); ++j) {
            bits[j] = sample(rng);
            encoder.code(models[j % 3], bits[j]);
        }
        encoder.finish();
        Range<false> decoder(encoder.output);
        models = {};
        for (size_t j = 0; j < bits.size(); ++j)
            require(decoder.code(models[j % 3]) == bits[j], "Range coder mismatch");
        decoder.finish();
    }
    std::cout << "256 zigzag values and 3200 randomized checks passed\n";
}
