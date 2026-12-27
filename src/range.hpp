#pragma once
#include "internal.hpp"
#include <cmath>

namespace sbps::detail {
// Profile 1 fixes the adaptation limit at 90. The arithmetic is identical
// to the default v2 model, including floor division for negative updates.
struct Model {
    uint16_t p = 32768;
    uint8_t n = 0;
    void update(int bit) {
        static constexpr auto rates = [] {
            std::array<int, 91> r{};
            for (int i = 0; i <= 90; ++i)
                r[i] = 327680 / (5 * i + 8);
            return r;
        }();
        int64_t delta = int64_t((bit ? 65535 : 0) - p) * rates[n];
        int change = static_cast<int>(delta >= 0 ? delta / 65536 : -((-delta + 65535) / 65536));
        p = static_cast<uint16_t>(std::clamp(p + change, 24, 65511));
        if (n < 90)
            ++n;
    }
};

// Build the cost table once, only when diagnostic statistics are requested.
inline double bitCost(int probability) {
    static const auto costs = [] {
        std::vector<double> table(65536);
        for (size_t i = 1; i < table.size(); ++i)
            table[i] = -std::log2(static_cast<double>(i) / 65536.);
        return table;
    }();
    return costs[probability];
}

template <bool writing> class Range {
    uint32_t low = 0, high = UINT32_MAX, value = 0;
    const Bytes *input = nullptr;
    std::size_t pos = 0;
    uint8_t next() {
        require(pos < input->size(), "Truncated range stream");
        return (*input)[pos++];
    }

  public:
    Bytes output;
    double *cost = nullptr;
    Range() { static_assert(writing); }
    explicit Range(const Bytes &data) : input(&data) {
        static_assert(!writing);
        for (int i = 0; i < 4; ++i)
            value = (value << 8) | next();
    }
    int code(Model &model, int bit = 0) {
        uint32_t mid = low + static_cast<uint32_t>((uint64_t(high - low) * model.p) >> 16);
        if constexpr (!writing)
            bit = value <= mid;
        else if (cost)
            *cost += bitCost(bit ? model.p : 65536 - model.p);
        if (bit)
            high = mid;
        else
            low = mid + 1;
        while (((low ^ high) & 0xff000000u) == 0) {
            if constexpr (writing)
                output.push_back(static_cast<uint8_t>(high >> 24));
            else
                value = (value << 8) | next();
            low <<= 8;
            high = (high << 8) | 255;
        }
        model.update(bit);
        return bit;
    }
    void finish() {
        if constexpr (writing) {
            for (int i = 0; i < 4; ++i) {
                output.push_back(static_cast<uint8_t>(low >> 24));
                low <<= 8;
            }
        } else
            require(pos == input->size() && value == low, "Invalid range stream termination");
    }
};
} // namespace sbps::detail
