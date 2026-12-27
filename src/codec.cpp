#include "internal.hpp"
#include <deque>
#include <future>
#include <istream>
#include <numeric>
#include <ostream>
#include <zlib.h>

namespace sbps {
namespace {
using namespace detail;
uint32_t checksum(const Bytes &bytes) {
    return static_cast<uint32_t>(crc32_z(0, bytes.data(), bytes.size()));
}
void put(Bytes &out, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint32_t get(const Bytes &data, size_t i) {
    return data[i] | uint32_t(data[i + 1]) << 8 | uint32_t(data[i + 2]) << 16 |
           uint32_t(data[i + 3]) << 24;
}
void write(std::ostream &out, const Bytes &bytes) {
    if (!bytes.empty())
        out.write(reinterpret_cast<const char *>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    require(bool(out), "SBPS write failed");
}
Bytes read(std::istream &in, size_t count) {
    // Old files can contain a single large block. A short stream should
    // fail without allocating its entire declared length.
    Bytes bytes;
    while (bytes.size() < count) {
        size_t offset = bytes.size();
        size_t chunk = std::min<size_t>(count - offset, 1 << 22);
        bytes.resize(offset + chunk);
        in.read(reinterpret_cast<char *>(bytes.data() + offset),
                static_cast<std::streamsize>(chunk));
        require(bool(in), "Truncated SBPS file");
    }
    return bytes;
}
void endOfFile(std::istream &in) {
    require(in.peek() == std::char_traits<char>::eof() && in.eof() && !in.bad(),
            "Unexpected trailing data or read error");
}
Image dimensions(const Bytes &header) {
    uint32_t w = get(header, 4), h = get(header, 8);
    require(w <= 65535 && h <= 65535, "Invalid image dimensions");
    return {static_cast<int>(w), static_cast<int>(h), 3, 8, {}};
}
Image legacy(std::istream &input, const Bytes &header, bool stored) {
    Image image = dimensions(header);
    auto size = image.byteCount();
    if (stored)
        image.data = read(input, size);
    else {
        auto lengths = read(input, 8);
        auto map = get(lengths, 0), payload = get(lengths, 4);
        require(map >= 4 && payload >= 4 && uint64_t(map) + payload + 8 < size,
                "Invalid v2 lengths");
        Packet packet{read(input, map), read(input, payload)};
        // The old experimental tiered model had no identifying flag.
        for (bool separate : {false, true}) {
            Residuals residuals{image.width, image.height, Planes(3), {}};
            try {
                unpack(packet, residuals, separate);
                reconstruct(residuals, image);
                if (checksum(image.data) == get(header, 12))
                    break;
            } catch (const std::runtime_error &) {
                if (separate)
                    throw;
            }
        }
    }
    endOfFile(input);
    require(checksum(image.data) == get(header, 12), "Invalid v2 checksum");
    return image;
}

struct Tile {
    int x, y, w, h;
    Image extract(const Image &source) const {
        Image part{w, h, source.channels, source.depth, {}};
        part.data.resize(part.byteCount());
        int stride = part.stride();
        for (int i = 0; i < h; ++i)
            std::copy_n(source.data.data() + ((y + i) * source.width + x) * stride, w * stride,
                        part.data.data() + i * w * stride);
        return part;
    }
    void insert(Image &target, const Image &part) const {
        int stride = part.stride();
        for (int i = 0; i < h; ++i)
            std::copy_n(part.data.data() + i * w * stride, w * stride,
                        target.data.data() + ((y + i) * target.width + x) * stride);
    }
};
std::vector<Tile> layout(const Image &image, bool progressive) {
    int edge = progressive ? 128 : 512;
    std::vector<Tile> tiles;
    for (int y = 0; y < image.height; y += edge)
        for (int x = 0; x < image.width; x += edge)
            tiles.push_back(
                {x, y, std::min(edge, image.width - x), std::min(edge, image.height - y)});
    return tiles;
}

// Read/emit in order. Only independent tile work runs on worker threads.
// Limit outstanding jobs so full-image intermediates never accumulate.
template <class MakeJob, class Emit>
void run(size_t count, unsigned threads, MakeJob makeJob, Emit emit) {
    using Result = decltype(makeJob(0)());
    std::deque<std::future<Result>> pending;
    auto flush = [&] {
        emit(pending.front().get());
        pending.pop_front();
    };
    for (size_t i = 0; i < count; ++i) {
        auto job = makeJob(i);
        if (threads == 1)
            emit(job());
        else {
            pending.push_back(std::async(std::launch::async, std::move(job)));
            if (pending.size() == threads)
                flush();
        }
    }
    while (!pending.empty())
        flush();
}
enum Coding : uint8_t { Stored, Med, Adaptive };
struct Encoded {
    uint32_t id, crc;
    Coding coding = Stored;
    Bytes predictors;
    Packet packet;
};
Encoded encodeTile(uint32_t id, Image tile, const Bytes &tiers, Mode mode, bool stats) {
    Encoded result{id, checksum(tile.data), Stored, {}, {}};
    size_t minimum = tile.byteCount();
    // All candidates have the same fixed-size header. Charge every variable
    // byte, including the block predictors and the entire tier map.
    auto consider = [&](const Residuals &r, const Bytes &map) {
        auto trial = pack(r, map, stats);
        size_t size = trial.payload.size() + trial.map.size() + r.predictors.size();
        if (size < minimum) {
            minimum = size;
            result.coding = r.predictors.empty() ? Med : Adaptive;
            result.predictors = r.predictors;
            result.packet = std::move(trial);
        }
    };
    for (bool adaptive : {false, true}) {
        if (adaptive && mode != Mode::Balanced && mode != Mode::Best)
            break;
        auto r = transform(tile, adaptive);
        if (adaptive && r.predictors.empty())
            continue;
        if (mode != Mode::Saliency)
            consider(r, {});
        if (!tiers.empty())
            consider(r, tiers);
    }
    if (result.coding == Stored)
        result.packet.payload = std::move(tile.data);
    return result;
}

Image readImage(std::istream &input, unsigned threads, bool partial, unsigned requested) {
    Bytes header = read(input, 16);
    const std::string magic(header.begin(), header.begin() + 4);
    if (!partial && (magic == "SBPR" || magic == "SBP2"))
        return legacy(input, header, magic == "SBPR");
    require(magic == "SBP3", "Unknown SBPS format");
    auto tail = read(input, 8);
    header.insert(header.end(), tail.begin(), tail.end());
    require(checksum(header) == get(read(input, 4), 0), "Header checksum mismatch");
    require(header[18] == 1 && header[19] <= 1, "Unsupported coding profile or flags");
    Image image = dimensions(header);
    image.channels = header[16];
    image.depth = header[17];
    size_t count = image.byteCount();
    bool progressive = header[19] != 0;
    require(!partial || progressive, "No progressive layer");
    auto tiles = layout(image, progressive);
    require(!partial || requested <= tiles.size(), "Too many preview tiles requested");
    if (progressive) {
        int w = (image.width + 15) / 16, h = (image.height + 15) / 16, s = image.stride();
        Bytes base = read(input, size_t(w) * h * s);
        require(checksum(base) == get(header, 20), "Preview checksum mismatch");
        if (partial) {
            image.data.resize(count);
            for (int i = 0; i < image.width * image.height; ++i) {
                int pos = (i / image.width / 16) * w + i % image.width / 16;
                std::copy_n(base.data() + pos * s, s, image.data.data() + i * s);
            }
        }
    } else
        require(get(header, 20) == 0, "Invalid preview field");

    Bytes seen(tiles.size());
    run(
        partial ? requested : tiles.size(), threads,
        [&](size_t) {
            auto h = read(input, 20);
            uint32_t id = get(h, 0), mode = get(h, 4), map = get(h, 8), len = get(h, 12),
                     crc = get(h, 16);
            require(id < tiles.size() && !seen[id] && mode <= Adaptive,
                    "Invalid tile identifier or predictor");
            seen[id] = 1;
            Tile box = tiles[id];
            Image tile{box.w, box.h, image.channels, image.depth, {}};
            size_t raw = tile.byteCount();
            size_t pred = mode == Adaptive ? size_t((box.w + blockSize - 1) / blockSize) *
                                                 ((box.h + blockSize - 1) / blockSize)
                                           : 0;
            if (mode == Stored)
                require(map == 0 && len == raw, "Invalid stored tile size");
            else
                require((!map || map >= 4) && len >= 4 && uint64_t(len) + map + pred < raw,
                        "Invalid tile lengths");
            auto predictors = read(input, pred);
            Packet packet{read(input, map), read(input, len)};
            return [=, packet = std::move(packet), predictors = std::move(predictors)]() mutable {
                if (mode == Stored)
                    tile.data = std::move(packet.payload);
                else {
                    Residuals r{box.w, box.h, Planes(tile.stride()), std::move(predictors)};
                    unpack(packet, r);
                    reconstruct(r, tile);
                }
                require(checksum(tile.data) == crc, "Tile checksum mismatch");
                return std::make_pair(box, std::move(tile));
            };
        },
        [&](const auto &pair) {
            if (image.data.empty())
                image.data.resize(count);
            pair.first.insert(image, pair.second);
        });
    if (!partial || requested == tiles.size()) {
        endOfFile(input);
        require(checksum(image.data) == get(header, 12), "Image checksum mismatch");
    }
    return image;
}
} // namespace

void encode(const Image &image, std::ostream &output, const Options &options, Stats *stats) {
    image.validate();
    require(options.threads >= 1 && options.threads <= 16, "Thread count must be 1..16");
    if (stats)
        *stats = {};
    auto tiles = layout(image, options.progressive);
    auto mode = options.mode;
    Image map;
    if (mode == Mode::Saliency || mode == Mode::Best || options.progressive)
        map = analyze(image, options).tiers;
    std::vector<uint32_t> order(tiles.size());
    std::iota(order.begin(), order.end(), 0u);
    Bytes base;
    if (options.progressive) {
        base = reduce(image, 16).data;
        std::vector<double> importance;
        for (auto box : tiles) {
            auto labels = box.extract(map).data;
            importance.push_back(std::accumulate(labels.begin(), labels.end(), 0.) /
                                 static_cast<double>(labels.size()));
        }
        std::stable_sort(order.begin(), order.end(),
                         [&](auto a, auto b) { return importance[a] < importance[b]; });
    }
    Bytes header{'S', 'B', 'P', '3'};
    put(header, image.width);
    put(header, image.height);
    put(header, checksum(image.data));
    header.push_back(static_cast<uint8_t>(image.channels));
    header.push_back(static_cast<uint8_t>(image.depth));
    header.push_back(1);
    header.push_back(options.progressive);
    put(header, checksum(base));
    put(header, checksum(header));
    write(output, header);
    write(output, base);
    run(
        order.size(), options.threads,
        [&](size_t i) {
            return [&, id = order[i]] {
                auto box = tiles[id];
                Bytes tiers;
                if (mode == Mode::Best || mode == Mode::Saliency)
                    tiers = box.extract(map).data;
                return encodeTile(id, box.extract(image), tiers, mode, stats != nullptr);
            };
        },
        [&](const Encoded &tile) {
            Bytes h;
            put(h, tile.id);
            put(h, tile.coding);
            put(h, static_cast<uint32_t>(tile.packet.map.size()));
            put(h, static_cast<uint32_t>(tile.packet.payload.size()));
            put(h, tile.crc);
            write(output, h);
            write(output, tile.predictors);
            write(output, tile.packet.map);
            write(output, tile.packet.payload);
            if (stats) {
                ++stats->tiles;
                stats->stored += tile.coding == Stored;
                stats->adaptive += tile.coding == Adaptive;
                stats->tiered += !tile.packet.map.empty();
                stats->mapBytes += tile.packet.map.size();
                stats->payloadBytes += tile.packet.payload.size();
                for (int i = 0; i < 3; ++i)
                    stats->tierBits[i] += tile.packet.tierBits[i];
            }
        });
}
Image decode(std::istream &input, unsigned threads) {
    require(threads >= 1 && threads <= 16, "Thread count must be 1..16");
    return readImage(input, threads, false, 0);
}
Image preview(std::istream &input, unsigned tiles) {
    return readImage(input, 1, true, tiles);
}
} // namespace sbps
