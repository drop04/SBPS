# SBPS

SBPS is a C++17 lossless image codec and command-line tool. It uses reversible
colour decorrelation, spatial prediction and adaptive binary range coding.
Optional importance tiers change the coding order. Progressive files also
deliver visually important tiles first.

## Build

Install a C++17 compiler, CMake 3.16+, Make, libpng and zlib. On Debian or Ubuntu:

```sh
sudo apt install g++ make cmake libpng-dev zlib1g-dev
make
./compress roundtrip photo.png
```

For JPEG and still WebP input, install `pkg-config libavcodec-dev libavutil-dev
libswscale-dev` before building. CMake detects these optional libraries.
For a PNG-only build, use `cmake -S . -B build -DSBPS_PHOTOS=OFF` and
`cmake --build build --target compress`. The CMake executable is `build/compress`.

## Use

```sh
./compress encode photo.png photo.sbps --best --verify --threads 4
./compress decode photo.sbps restored.png --threads 4
./compress encode photo.png experiment.sbps debug/ --saliency --stats
./compress roundtrip photo.png --balanced
```

| Mode | Candidates per tile |
|---|---|
| `--fast` (default) | Single tier with a median edge detector (MED) predictor |
| `--balanced` | Fast plus adaptive prediction on 32 × 32 blocks |
| `--saliency` | Three importance tiers with MED prediction |
| `--best` | Both predictors with and without importance tiers |

Each tile keeps the smallest candidate including its predictor and tier data.
Every mode can store incompressible tiles directly. With the same layout,
`--best` is at least as compact as every other mode. It can require four
entropy coding passes. Default encoding skips saliency analysis to save time.

- `--threads N` processes up to 16 independent tiles concurrently. Default 1.
- `--verify` decodes and compares every sample before replacing the destination.
  `roundtrip` performs the comparison in memory.
- `--stats` reports tile counts, actual map and payload bytes, and estimated
  entropy costs for coded bits. Single-tier bits count toward tier 1.
- The optional debug directory receives analysis-grid `seg.png` and
  `saliency.png`, full-size `tiermap.png` and a whole-image MED `residual.png`.
  These visualize candidate inputs even when a different coding mode wins.

The CLI rejects input/output aliases and publishes completed files by rename.
Exit codes are 0 for success, 1 for usage and 2 for processing errors.

### Progressive preview

```sh
./compress encode photo.png progressive.sbps --progressive --best
./compress preview progressive.sbps coarse.png
./compress preview progressive.sbps refined.png 1
./compress decode progressive.sbps final.png
```

A progressive file starts with a reduced image, followed by independently
coded 128 × 128 tiles ordered by mean importance. Preview expands the base
and replaces the first N tiles with exact pixels. It can read an incomplete
file through the last requested tile. Only a full decode verifies the entire
image. The preview layer and smaller tiles generally cost extra space.

### What survives a round trip

SBPS preserves decoded grayscale, grayscale-alpha, RGB and RGBA samples at
8 or 16 bits. Palette colours and PNG transparency are expanded, and 1/2/4-bit
gray becomes 8-bit. JPEG and WebP are decoded to 8-bit RGB or RGBA. Different
JPEG decoders can round colours differently. Output is PNG. Original file
bytes, metadata, ICC profiles, EXIF orientation and animations are outside the
format. Keep originals when these matter.

The writer emits SBP3. The reader accepts SBP3, SBPR and SBP2 with the default
adaptation limit, including the old per-tier model experiment. Previous readers
cannot open SBP3. See the [format specification](docs/file-format.md).

## Library

Link the CMake target `sbps` and include [the public header](include/sbps/codec.hpp).
The codec works on streams and throws exceptions on invalid input or I/O errors.

```cpp
#include <sbps/codec.hpp>
#include <sstream>

auto image = sbps::loadImage("photo.png");
sbps::Options options;
options.mode = sbps::Mode::Best;
options.threads = 4;
std::stringstream bytes;
sbps::encode(image, bytes, options);
auto restored = sbps::decode(bytes);
```

Saliency uses colour, local variance and Sobel edges on a grid with longest
side at most 512 pixels. Sampled k-means stops when labels stabilize. Smoothed
contrast and centre bias combine with cluster weights to assign three tiers.
`Options` exposes the two thresholds, class count (2–32) and iteration cap
(1–100). The decoder reads tier labels directly from the stream.

Standard tiles are 512 × 512. Tile buffers are bounded by worker count.
The decoded image, source image and optional importance map still use
whole-image storage. Limits are 65,535 per side, 2²⁸ pixels and 1 GiB of
uncompressed samples. Legacy files require more scratch space than SBP3.

## Test and measure

```sh
sudo apt install python3-pil python3-numpy
make test
python3 tests/gen_images.py build/images
python3 tests/bench.py ./compress build/images/*.png --runs 3
cmake --build build --target ablation
build/ablation build/images/gradient.png build/images/photo_like.png
```

The tests exercise all 256 signed residual values, 3,200 randomized checks,
reference bitstreams, CLI input handling, native sample formats, corrupted
files and partial previews. For Clang sanitizers:

```sh
cmake -S . -B build-san -DCMAKE_CXX_COMPILER=clang++ -DSBPS_SANITIZE=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-san
(cd build-san && ctest --output-on-failure)
```

The benchmark reports total bytes, bits per pixel, tier-map bytes and median
CLI times including startup and disk I/O. Add `--rss` for peak KiB with GNU time
or `--external` for RGB size comparisons against Pillow PNG and available FFmpeg
encoders for JPEG-LS, JPEG XL, QOI and lossless WebP. The script verifies
decoded pixels. Use 8-bit RGB for exact cross-codec comparisons.

The ablation tool isolates each stage on one whole-image stream. It reports
bytes using one model per bit plane and channel, then adds colour decorrelation,
MED prediction, spatial contexts and finally tiering. The last candidate
includes its map. These measurements exclude container overhead and raw fallback.

### Reproducible examples

Encoded bytes on two synthetic 320 × 256 images from `tests/gen_images.py`.
Run the benchmark above with `--external` to include the PNG baseline.
PNG sizes can vary with library versions.

| Input | PNG level 6 | Fast | Balanced | Saliency | Best |
|---|---:|---:|---:|---:|---:|
| Gradient | 1,326 | 4,965 | 4,567 | 5,356 | 4,567 |
| Noisy photo-like pattern | 142,384 | 149,412 | 149,412 | 150,199 | 149,412 |

Both patterns favour PNG. Test representative images before choosing a codec.
