#include "range.hpp"

namespace sbps::detail {
namespace {
template <bool writing, class Map> void codeMap(Range<writing> &coder, Map &map, int w) {
    std::array<Model, 81> first{}, second{};
    for (int i = 0; i < static_cast<int>(map.size()); ++i) {
        bool left = i % w != 0, top = i >= w;
        int west = left ? map[i - 1] - 1 : 0, north = top ? map[i - w] - 1 : 0;
        int nw = top && left ? map[i - w - 1] - 1 : 0,
            ne = top && i % w != w - 1 ? map[i - w + 1] - 1 : 0;
        int ctx = ((west * 3 + north) * 3 + nw) * 3 + ne;
        if constexpr (writing)
            require(map[i] >= 1 && map[i] <= 3, "Invalid tier");
        int a = coder.code(first[ctx], map[i] > 1);
        int b = a ? coder.code(second[ctx], map[i] > 2) : 0;
        if constexpr (!writing)
            map[i] = static_cast<uint8_t>(1 + a + b);
    }
    coder.finish();
}

int level(int v) {
    return v == 0 ? 0 : v == 1 ? 1 : v < 4 ? 2 : 3;
}
int activity(int v) {
    // Bit length saturated at seven. The input is at most 6 * 127.
    static constexpr auto lengths = [] {
        std::array<int, 128> t{};
        for (int i = 1; i < 128; ++i)
            t[i] = 1 + t[i / 2];
        return t;
    }();
    return lengths[std::min(v, 127)];
}

// Higher planes are always known. West and north bits in this plane are
// available only if their tier was visited already or matches the current one.
template <bool writing, class Data>
void codePlanes(Range<writing> &coder, Data &r, const Bytes &tiers, bool separate,
                std::array<double, 3> *bits = nullptr) {
    int w = r.width, n = w * r.height;
    std::array<std::vector<int>, 3> lists;
    if (!tiers.empty())
        for (int i = 0; i < n; ++i)
            lists[tiers[i] - 1].push_back(i);
    for (int shift = 7; shift >= 0; --shift)
        for (size_t c = 0; c < r.planes.size(); ++c) {
            std::array<Model, 512> models{};
            auto &plane = r.planes[c];
            const int above = shift + 1;
            auto visit = [&](int i, int tier) {
                int x = i % w;
                int west = x ? plane[i - 1] : 0, north = i >= w ? plane[i - w] : 0;
                int nw = i >= w && x ? plane[i - w - 1] : 0;
                int ne = i >= w && x < w - 1 ? plane[i - w + 1] : 0;
                int act =
                    2 * (west >> above) + 2 * (north >> above) + (nw >> above) + (ne >> above);
                int bw = (west >> shift) & 1, bn = (north >> shift) & 1;
                if constexpr (writing) {
                    if (tier) {
                        if (x && tiers[i - 1] > tier)
                            bw = 0;
                        if (i >= w && tiers[i - w] > tier)
                            bn = 0;
                    }
                }
                int cross = c ? level(r.planes[c - 1][i] >> shift) : 0;
                int ctx = (((level(plane[i] >> above) * 8 + activity(act)) * 2 + bw) * 2 + bn) * 4 +
                          cross;
                int bit = coder.code(models[ctx], (plane[i] >> shift) & 1);
                if constexpr (!writing)
                    plane[i] |= static_cast<uint8_t>(bit << shift);
            };
            if (tiers.empty()) {
                if (bits)
                    coder.cost = &(*bits)[0];
                for (int i = 0; i < n; ++i)
                    visit(i, 0);
            } else
                for (int t = 0; t < 3; ++t) {
                    if (separate && t)
                        models = {};
                    if (bits)
                        coder.cost = &(*bits)[t];
                    for (int i : lists[t])
                        visit(i, t + 1);
                }
        }
    coder.finish();
}
} // namespace

Packet pack(const Residuals &r, const Bytes &tiers, bool stats) {
    Packet packet;
    if (!tiers.empty()) {
        require(tiers.size() == size_t(r.width) * r.height, "Invalid tier map size");
        Range<true> map;
        codeMap(map, tiers, r.width);
        packet.map = std::move(map.output);
    }
    Range<true> payload;
    codePlanes(payload, r, tiers, false, stats ? &packet.tierBits : nullptr);
    packet.payload = std::move(payload.output);
    return packet;
}

void unpack(const Packet &packet, Residuals &r, bool legacyTiered, Bytes *decodedTiers) {
    size_t n = size_t(r.width) * r.height;
    Bytes tiers;
    if (!packet.map.empty()) {
        Range<false> map(packet.map);
        tiers.resize(n);
        codeMap(map, tiers, r.width);
    }
    Range<false> payload(packet.payload);
    for (auto &plane : r.planes)
        plane.assign(n, 0);
    codePlanes(payload, r, tiers, legacyTiered);
    if (decodedTiers)
        *decodedTiers = std::move(tiers);
}
} // namespace sbps::detail
