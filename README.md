# pyr53

**Fast, zero-table lossless RGB8 image codec** combining a reversible integer 5/3 wavelet pyramid with 4-lane context-switched Finite State Entropy (FSE) — **smaller and ~44× faster to decode than OpenJPEG JPEG 2000 lossless**, and **faster to decode than QOI at 35% smaller file size**.

| Codec (12 CLIC valid, 1 thread) | Bytes | bpp | vs OpenJPEG J2K | enc MP/s | dec MP/s |
|---|---:|---:|---:|---:|---:|
| **`pyr53` (whole, default)** | **32,708,638** | **9.005** | **−1.13%** | **95.8** | **150.1** |
| **`pyr53` (`-t 1024`, tiled)** | **32,744,692** | **9.015** | **−1.02%** | **92.8** | **141.8** |
| PALIC-2 (`.pln`, 288×288) | 32,942,571 | 9.069 | −0.42% | 185.7 | 82.3 |
| WebP 1.2 (`-lossless`) | 32,802,254 | 9.030 | −0.85% | 1.7 | 35.1 |
| OpenJPEG 2.5 (J2K 5/3) | 33,082,113 | 9.108 | 0.00% | 2.9 | 3.4 |
| OpenJPH 0.9 (HTJ2K 5/3) | 35,530,574 | 9.782 | +7.40% | 16.3 | 44.2 |
| JPEG XL 0.7 (`-d 0 -e 1`) | 36,890,821 | 10.156 | +11.51% | 10.1 | 20.3 |
| JPEG XL 0.7 (`-d 0 -e 7`) | 30,015,198 | 8.263 | −9.27% | 0.4 | 6.2 |
| PNG (`optipng -o2`) | 42,806,844 | 11.785 | +29.40% | 0.3 | 34.7 |
| QOI | 50,232,855 | 13.829 | +51.84% | 102.1 | 142.5 |

Quick start:

```sh
make && make test
./pyr53 enc input.ppm output.p53
./pyr53 dec output.p53 restored.ppm
```

---

## Benchmarks & Methodology

- **Dataset:** 12 photographic images from the [CLIC 2020 Professional Validation](https://compression.cc/) set (`29,059,261` pixels total; RGB8 PPM P6, lossless roundtrip verified on every file).
- **Machine:** Intel Xeon Platinum 8481C (L1d 48 KiB, L2 2 MiB), Linux x86_64, `g++ 12.2.0 -O3 -march=native -std=c++17`, **single-threaded**.
- **File sizes:** measured on **actual `.p53` files** including the 14-byte header and (when tiled) the `uint32_t` tile-length index.
- **Timing note:** `pyr53`, `QOI`, and `PALIC-2` are timed in-memory (best of 5 runs); `opj_compress`, `ojph_compress`, `cjxl`, `cwebp`, and `optipng` are timed end-to-end as CLI processes (including file I/O).

### Detailed Results (12 CLIC 2020 Professional Valid, 1 thread)

| Codec | Version & Command | Total Bytes | bpp | enc MP/s | dec MP/s |
|---|---|---:|---:|---:|---:|
| **`pyr53` (`-t 0`, default)** | `./pyr53 bench -t 0 -r 5 *.ppm` | **32,708,638** | **9.0047** | **95.8** | **150.1** |
| **`pyr53` (`-t 1024`)** | `./pyr53 bench -t 1024 -r 5 *.ppm` | **32,744,692** | **9.0146** | **92.8** | **141.8** |
| `pyr53` (`-t 512`) | `./pyr53 bench -t 512 -r 5 *.ppm` | 32,906,518 | 9.0591 | 80.6 | 118.5 |
| PALIC-2 (`palic-2r`) | `palic-2r bench <dir> -r 5` (`288×288` tiles) | 32,942,571 | 9.0691 | 185.7 | 82.3 |
| OpenJPEG | `2.5.0`: `opj_compress -i in.ppm -o out.j2k -threads 1` | 33,082,113 | 9.1075 | 2.90 | 3.42 |
| OpenJPH (HTJ2K) | `0.9.0`: `ojph_compress -i in.ppm -o out.j2c -reversible true` | 35,530,574 | 9.7815 | 16.29 | 44.16 |
| JPEG XL (`-e 1`) | `0.7.0`: `cjxl in.ppm out.jxl -d 0 -e 1 --num_threads=0` | 36,890,821 | 10.1560 | 10.10 | 20.28 |
| JPEG XL (`-e 7`) | `0.7.0`: `cjxl in.ppm out.jxl -d 0 -e 7 --num_threads=0` | 30,015,198 | 8.2632 | 0.36 | 6.17 |
| WebP lossless | `1.2.4`: `cwebp -lossless in.png -o out.webp` / `dwebp -ppm` | 32,802,254 | 9.0304 | 1.74 | 35.09 |
| PNG (`optipng`) | `0.7.7`: `optipng -o2` (decode via Pillow / libpng) | 42,806,844 | 11.7847 | 0.31 | 34.65 |
| QOI | upstream `qoi.h`, in-memory C bench (`-O3 -march=native`) | 50,232,855 | 13.8291 | 102.1 | 142.5 |

---

## How It Works

```text
RGB8 (W × H)
  │
  ▼  Reversible Color Transform (JPEG 2000 RCT: Y, U, V in int16)
  │
  ▼  Reversible Integer 5/3 Wavelet Pyramid (AVX2 + scalar fallback)
  │    ├─ plane area w*h > 16384  ──▶ strided in-place on tile buffer
  │    └─ plane area w*h <= 16384 ──▶ compact L1d in-place buffer (≤ 32 KiB/plane)
  │
  ├── Detail Subbands (HL, LH, HH while w*h > 4096 and min(w, h) > 4, max 8 levels)
  │     └─ 3×3-smoothed parent activity map ─▶ 1 class per 2×2 quad (4 / 6 / 8 classes)
  │        └─ 4-lane dynamic FSE (tableLog ≤ 10, un-zigzag folded into decode table)
  │
  └── Coarsest LL Thumbnail (w*h <= 4096, ≤ 8 KiB/plane)
        └─ 5/3 down to min(w, h) ≤ 4 ─▶ reversible integer Haar to 1×1 + 2-byte DC
           └─ 25-symbol half-octave exponent alphabet (e25) in 1-class 4-lane FSE
              (tableLog ≤ 8) + raw LSB mantissa bits (zero static tables)
```

Where the speed and compression come from:
- **Zero left-neighbor dependencies in entropy coding:** every 2×2 quad of detail coefficients shares a single context class computed from the already-decoded coarser parent level (3×3 cross-smoothed across HL/LH/HH). All 4 corners of the quad decode in parallel across 4 independent FSE lanes from one shared table pointer, with signed un-zigzag pre-folded into each 32-bit decode-table entry.
- **L1d in-place wavelet tail (`w * h <= 16384`):** at deep pyramid levels, strided row steps (`W << l`) hit 32–64 KiB power-of-two L1d set aliasing and TLB misses. Packing the plane into a dense L1d buffer with stride padding (`+8` samples on multiples of 64) speeds up the lower 5/3 levels by ~2×.
- **Zero-table `e25` thumbnail coding (`w * h <= 4096`):** stopping the main pyramid by plane area keeps thumbnail size bounded at ≤ 8 KiB regardless of aspect ratio. Decomposing the thumbnail down to a single 2-byte DC via 5/3 + reversible integer Haar (works on arbitrary non-square rectangles) and coding zigzag magnitudes as 25 half-octave exponent symbols (`0..4` exact, higher values split into exponent + raw mantissa bits) shrinks the FSE frequency header ~15× and fits the decode table in ≤ 1 KiB of L1d.
- **No static trained tables:** every stream builds its own dynamic FSE table from the image/tile itself — zero corpus bias and zero static lookup bloat.

---

## Container Format (`.p53` v1)

All multi-byte integer fields are little-endian.

| Offset | Size | Field | Description |
|---|---:|---|---|
| `0` | 4 B | `magic` | `"P53\x01"` (format magic + version byte `1`) |
| `4` | 4 B | `width` | `uint32_t` image width (`>= 1`) |
| `8` | 4 B | `height` | `uint32_t` image height (`>= 1`) |
| `12` | 2 B | `tile_size` | `uint16_t`: `0` = whole image (no tile index); `> 0` = `TS × TS` independent tiles |
| `14` | `4 × nx × ny` B | `tile_sizes[]` | **Present only if `tile_size > 0`:** `uint32_t` byte length of each tile in row-major order (`nx = ceil(W/TS)`, `ny = ceil(H/TS)`) |
| `payload_offset` | … | `tiles[]` | Independent tile payload(s) in row-major order |

**Format version & compatibility:** byte `3` of the magic (`0x01`) identifies `.p53` v1. Decoders must reject unknown version bytes. Any future bitstream change (e.g., 16-bit depth or alpha support) will bump the version byte.

---

## Build, Test & Requirements

- **Requirements:** C++17 and C99 compiler (`g++` or `clang++`), x86_64 with AVX2 for full speed, or any 64-bit CPU (x86_64 / ARM64) using the bit-exact scalar path. No external dependencies beyond the vendored FSE C files in `third_party/fse/`.

```sh
# GNU Make (native AVX2)
make
make test

# CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Portable scalar-only build (0-byte diff vs AVX2)
make clean
make OPT="-O3 -DPYR53_SCALAR_ONLY" test
```

`test_roundtrip` runs **168 automated checks** across odd/edge dimensions (`1×1`, `2×1`, `5×3`, `17×17`, `33×17`, `60×59`, `128×128`, `256×128`, `200×5`, `5×200`, `701×333`, `1001×776`), flat / gradient / high-entropy noise patterns, `tile_size = 0, 288, 512, 1024`, and `decode_tile()` random-access verification.

---

## CLI Reference

```sh
pyr53 enc [-t TILE_SIZE] input.ppm output.p53
pyr53 dec input.p53 output.ppm
pyr53 bench [-t TILE_SIZE] [-r REPS] file1.ppm [file2.ppm ...]
```

- `-t N`: tile size in pixels (`0` = whole image with no tile index [default]; e.g. `-t 1024` for `+0.11%` size with O(1) tile indexing, or `-t 512` for tighter per-tile RAM).
- `-r N`: benchmark repetitions per image (default `5`, reports best-of-N).

---

## C++17 Library API (`include/pyr53.h`)

```cpp
#include "pyr53.h"

// Encode whole image (tile_size = 0) or tiled with uint32 index (e.g. 1024)
std::vector<uint8_t> bitstream = pyr53::encode(rgb.data(), width, height, /*tile_size=*/1024);

// Full-image decode
uint32_t w = 0, h = 0;
std::vector<uint8_t> restored = pyr53::decode(bitstream.data(), bitstream.size(), w, h);

// O(1) random-access single-tile decode
pyr53::Header hdr;
if (pyr53::parse_header(bitstream.data(), bitstream.size(), hdr)) {
    std::vector<uint8_t> tile_rgb;
    uint32_t tw = 0, th = 0;
    pyr53::decode_tile(bitstream.data(), bitstream.size(), hdr, /*tile_idx=*/0, tile_rgb, tw, th);
}
```

---

## Current Limitations

- **8-bit RGB only:** grayscale, RGBA (alpha), 10–16 bit depths, and chroma subsampling are not supported in v1.
- **Single-threaded CLI/API:** encoding and decoding currently run on 1 thread. Tiled `.p53` files (`-t 1024` / `-t 512`) already include the `uint32_t` tile-length index and `decode_tile()` API so callers can decode tiles in parallel across threads.
- **CLI I/O:** the standalone CLI reads/writes binary PPM (`P6`) only.

---

## Origin & Related Repositories

`pyr53` was developed in the [vovach777](https://github.com/vovach777) compression research lab alongside:
- [llcomp](https://github.com/vovach777/llcomp) — lossless image compression research & prototypes
- [plt2](https://github.com/vovach777/plt2) — PALIC-2 lossless codec

---

## License

- `pyr53` (`include/`, `src/`, `tests/`, build files): **MIT License** — see [`LICENSE`](LICENSE).
- Vendored Finite State Entropy (`third_party/fse/`): **BSD 2-Clause License** (Copyright Yann Collet) — see [`third_party/fse/LICENSE`](third_party/fse/LICENSE).
