#include "internal.hpp"
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>

namespace {
namespace fs = std::filesystem;
using namespace sbps;
using detail::require;
int usage() {
    std::cerr << "Usage:\n"
                 "  compress encode IMAGE OUTPUT.sbps [DEBUG_DIR] [options]\n"
                 "  compress roundtrip IMAGE [options]\n"
                 "  compress decode INPUT.sbps OUTPUT.png [--threads N]\n"
                 "  compress preview INPUT.sbps OUTPUT.png [TILES]\n"
                 "Options: --fast | --balanced | --saliency | --best, --threads 1..16,\n"
                 "         --stats, --verify, --progressive\n";
    return 1;
}

unsigned number(const std::string &text) {
    unsigned n = 0;
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, n);
    require(result.ec == std::errc{} && result.ptr == end, "Expected unsigned integer");
    return n;
}

void distinct(const fs::path &source, const fs::path &target) {
    require(fs::weakly_canonical(source) != fs::weakly_canonical(target) &&
                (!fs::exists(target) || !fs::equivalent(source, target)),
            "Input and output paths must differ");
}

// Use a newly created sibling directory. Renaming the completed file on
// the same filesystem keeps the previous output intact on failure.
template <class Write> void publish(const fs::path &target, Write write) {
    require(!fs::exists(target) || fs::is_regular_file(target), "Expected a file destination");
    fs::path dir;
    std::random_device random;
    for (int i = 0; i < 8; ++i) {
        dir = target.parent_path() / (".sbps-" + std::to_string(random()));
        if (fs::create_directory(dir))
            break;
        dir.clear();
    }
    require(!dir.empty(), "Cannot create temporary output directory");
    auto tmp = dir / "output";
    try {
        write(tmp);
        fs::rename(tmp, target);
    } catch (...) {
        std::error_code ignored;
        fs::remove(tmp, ignored);
        fs::remove(dir, ignored);
        throw;
    }
    fs::remove(dir);
}

void debugImages(const Image &image, const Options &options, const fs::path &dir,
                 const fs::path &source, const fs::path &target) {
    fs::create_directories(dir);
    auto save = [&](const char *name, const Image &data) {
        auto path = dir / name;
        distinct(source, path);
        distinct(target, path);
        publish(path, [&](const auto &tmp) { savePNG(tmp, data); });
    };
    auto maps = detail::analyze(image, options);
    save("seg.png", maps.classes);
    save("saliency.png", maps.saliency);
    Image colors{image.width, image.height, 3, 8, {}};
    colors.data.resize(colors.byteCount());
    for (size_t i = 0; i < maps.tiers.data.size(); ++i)
        colors.data[3 * i + maps.tiers.data[i] - 1] = 255;
    save("tiermap.png", colors);
    auto residual = detail::transform(image, false).planes.front();
    for (auto &v : residual)
        v = static_cast<uint8_t>(std::min(255, 16 * std::abs(detail::unzigzag(v))));
    save("residual.png", Image{image.width, image.height, 1, 8, std::move(residual)});
}

int run(int argc, char **argv) {
    if (argc < 3)
        return usage();
    std::string command = argv[1];
    bool check = command == "roundtrip", encodeMode = command == "encode" || check;
    if ((!check && argc < 4) || (!encodeMode && command != "decode" && command != "preview"))
        return usage();
    fs::path source = argv[2], target = check ? fs::path{} : argv[3], debug;
    bool verify = check, stats = false, modeGiven = false;
    Options options;
    if (!check)
        distinct(source, target);
    if (command == "preview" && argc > 5)
        return usage();
    for (int i = check ? 3 : 4; i < argc && command != "preview"; ++i) {
        std::string arg = argv[i];
        if (arg == "--threads" && i + 1 < argc) {
            options.threads = number(argv[++i]);
            require(options.threads >= 1 && options.threads <= 16, "Thread count must be 1..16");
            continue;
        }
        if (!encodeMode)
            return usage();
        if (arg == "--stats")
            stats = true;
        else if (arg == "--verify")
            verify = true;
        else if (arg == "--progressive")
            options.progressive = true;
        else if (!check && !arg.empty() && arg[0] != '-' && debug.empty())
            debug = arg;
        else if (!modeGiven) {
            modeGiven = true;
            if (arg == "--fast")
                options.mode = Mode::Fast;
            else if (arg == "--balanced")
                options.mode = Mode::Balanced;
            else if (arg == "--best")
                options.mode = Mode::Best;
            else if (arg == "--saliency")
                options.mode = Mode::Saliency;
            else
                return usage();
        } else
            return usage();
    }
    if (!encodeMode) {
        std::ifstream in(source, std::ios::binary);
        require(bool(in), "Cannot open input file");
        auto image = command == "preview" ? preview(in, argc == 5 ? number(argv[4]) : 0)
                                          : decode(in, options.threads);
        publish(target, [&](const auto &tmp) { savePNG(tmp, image); });
        return 0;
    }
    auto image = loadImage(source);
    if (!debug.empty())
        debugImages(image, options, debug, source, target);
    Stats report;
    auto start = std::chrono::steady_clock::now();
    auto compress = [&](std::ostream &out) {
        encode(image, out, options, stats ? &report : nullptr);
        auto ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        std::cout << image.width << "x" << image.height << "  " << image.data.size()
                  << " raw bytes -> " << out.tellp() << " bytes  " << ms << " ms\n";
    };
    auto compare = [&](std::istream &in) {
        require(decode(in, options.threads) == image, "Round trip mismatch");
        std::cout << "Lossless verification passed\n";
    };
    if (check) {
        std::stringstream stream;
        compress(stream);
        compare(stream);
    } else
        publish(target, [&](const auto &tmp) {
            std::ofstream out(tmp, std::ios::binary);
            out.exceptions(std::ios::failbit | std::ios::badbit);
            compress(out);
            out.close();
            if (verify) {
                std::ifstream in(tmp, std::ios::binary);
                compare(in);
            }
        });
    if (stats)
        std::cout << "tiles=" << report.tiles << " stored=" << report.stored
                  << " adaptive=" << report.adaptive << " tiered=" << report.tiered
                  << " map_bytes=" << report.mapBytes << " payload_bytes=" << report.payloadBytes
                  << " estimated_bits=" << report.tierBits[0] << "," << report.tierBits[1] << ","
                  << report.tierBits[2] << "\n";
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << "\n";
        return 2;
    }
}
