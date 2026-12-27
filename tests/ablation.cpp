// Compare whole-image streams without tile headers, raw fallback or predictor selection.
#include "range.hpp"
#include <iostream>

using namespace sbps;
using namespace sbps::detail;

size_t plain(const Planes &planes) {
    Range<true> encoder;
    for (int shift = 7; shift >= 0; --shift)
        for (const auto &plane : planes) {
            Model model;
            for (uint8_t v : plane)
                encoder.code(model, (v >> shift) & 1);
        }
    encoder.finish();
    return encoder.output.size();
}

int main(int argc, char **argv) try {
    std::cout << "image,plain,color,med,context,context_with_tiers,map\n";
    for (int i = 1; i < argc; ++i) {
        Image image = loadImage(argv[i]);
        Planes raw(image.stride());
        for (size_t j = 0; j < image.data.size(); ++j)
            raw[j % raw.size()].push_back(image.data[j]);
        auto baseline = plain(raw);
        raw.clear();
        auto color = plain(split(image).planes);
        auto med = transform(image, false);
        auto context = pack(med, {}, false).payload.size();
        auto tiers = pack(med, analyze(image, {}).tiers.data, false);
        std::cout << argv[i] << ',' << baseline << ',' << color << ',' << plain(med.planes) << ','
                  << context << ',' << tiers.map.size() + tiers.payload.size() << ','
                  << tiers.map.size() << '\n';
    }
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
