# SBP3 file format

All integer fields are unsigned little-endian unless specified. CRC-32 uses
zlib's IEEE CRC-32 with initial argument zero. Checksums detect accidental damage.
All sample buffers are interleaved in raster order, with 16-bit samples stored
most-significant byte first.

## Header

| Offset | Bytes | Value |
|---:|---:|---|
| 0 | 4 | ASCII `SBP3` |
| 4 | 4 | Width |
| 8 | 4 | Height |
| 12 | 4 | CRC-32 of all reconstructed sample bytes |
| 16 | 1 | Channels, 1 gray, 2 gray-alpha, 3 RGB, 4 RGBA |
| 17 | 1 | Bits per sample, 8 or 16 |
| 18 | 1 | Entropy profile, 1 |
| 19 | 1 | Flags, 0 normal or 1 progressive |
| 20 | 4 | Base layer CRC-32 or zero when absent |
| 24 | 4 | CRC-32 of bytes 0 through 23 |

Dimensions are positive. A normal file has 512-pixel square tiles. A progressive
file has 128-pixel square tiles and a raw base layer immediately following the
header. The base measures ceil(width / 16) × ceil(height / 16) in the native
pixel format. Each preview pixel fills the corresponding clipped 16 × 16 area.
The encoder samples the centre of each area, clamped to the image.

## Tile records

Tiles have row-major IDs starting at zero. Clip the final row and column to
the image. Each ID occurs exactly once in any order. The file ends after the
last tile. The record starts with five 32-bit words.

| Word | Meaning |
|---:|---|
| 0 | Tile ID |
| 1 | Coding, 0 stored, 1 MED, 2 adaptive |
| 2 | Tier-map byte count, 0 for raster order |
| 3 | Payload byte count |
| 4 | CRC-32 of the tile's reconstructed interleaved sample bytes |

The variable data follows in this order.

1. For coding 2 only, one predictor byte per clipped 32 × 32 block, raster order.
   All lanes of each block share its predictor.
2. Optional range-coded tier map.
3. Raw samples for coding 0 or a range-coded residual payload for coding 1 or 2.

Stored tiles have no map and exactly the expected raw byte count. Coded tiles
have fewer total variable bytes than raw samples. All range streams have at
least four bytes. No model or prediction state crosses tile boundaries.

## Transform and prediction

Split pixels into byte lanes in sample order. For colour input replace R, G, B
by G, R−G, B−G modulo 256. Apply separately to high and low bytes for 16-bit
samples. Alpha and gray are unchanged. For each lane predict from reconstructed
west A, north B and northwest C. At the top edge substitute A for B and C.
At the left edge substitute B for A and C. At the origin all are zero.

Let P = A+B−C. Predictor IDs are 0 MED (P clamped between A and B), 1 A, 2 B,
3 P, 4 Paeth (closest of A, B and C to P, ties in that order), 5 zero.
Map sample minus prediction modulo 256 to signed e in [−128,127].
The residual byte is 2e for nonnegative e or −2e−1 otherwise. Reverse these
steps to reconstruct. See [transform.cpp](../src/transform.cpp).

## Entropy profile 1

Each [range stream](../src/range.hpp) starts with interval [0, 2³²−1].
The decoder reads four big-endian bytes into its code register. Split at
low + floor((high−low) × p / 65536). A value at or below the split codes 1
and sets high to the split. Otherwise set low to split + 1. While both
bounds have the same high byte, emit that byte, shift the bounds left eight
bits and fill high's low byte with 255. The decoder shifts the next byte
into its register. Finish by emitting low as four big-endian bytes. Decoding
must exhaust the stream with register equal to low.

Each model starts at p = 32768, n = 0. After a bit, set rate to
floor(327680 / (5n + 8)). Add floor(((65535 × bit) − p) × rate / 65536)
to p and clamp to [24,65511]. Increment n up to 90.

The map codes labels 1–3 in raster order. Context is the base-three index
of west, north, northwest and northeast labels minus one, with missing digits
zero. Code label > 1, then label > 2 only when the first bit is one, using
separate banks of 81 models.

Process residual bit positions 7 down to 0, then lanes in order, then tiers
1 through 3, raster order within each. Without a map use one raster pass.
Reset 512 models for each position and lane. At bit position s, let q be
a residual shifted right by s+1 and L(v) be 0, 1, 2 or 3 for v equal to 0, 1,
2–3 or ≥4 respectively. Compute the following context components.

- A = L(q of current pixel).
- B = bit length of 2qW + 2qN + qNW + qNE, saturated to 7, with bit length of zero equal to zero.
- C and D = current bits of west and north. Unavailable bits or pixels are zero.
- E = L(previous lane at this pixel shifted right by s), zero for the first lane.

The index is ((((A × 8 + B) × 2 + C) × 2 + D) × 4 + E).
See [entropy.cpp](../src/entropy.cpp) for the shared coding order.

## Legacy files

`SBPR` uses the first 16 header bytes followed by raw 8-bit RGB.
`SBP2` uses the first 16 bytes followed by 32-bit map and payload sizes
and the two range streams, for one whole-image RGB tile with MED prediction.
Older experimental builds omitted a model identifier. The reader first tries
shared models, then resets them per tier for legacy streams. Other experimental
adaptation limits are unsupported.
