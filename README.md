# pyr53

**Fast lossless RGB8 / Gray8 photographic image codec** with **no trained/static tables**, combining a reversible integer 5/3 wavelet pyramid with 4-lane context-switched Finite State Entropy (FSE) — **27.7% smaller than PNG as distributed**, **1.7% smaller and ~30× faster to decode than OpenJPEG JPEG 2000 lossless** (same CLI measurement; **136 MP/s** in-memory), and **2.0% smaller with ~2.4× faster CLI decode than HALIC 0.7.2**.

| Codec (CLIC 2020 train 59, 1 thread) | Bytes | bpp | vs PNG | vs J2K | enc MP/s | dec MP/s | Method |
|---|---:|---:|---:|---:|---:|---:|---|
| PNG (as distributed) | 185,624,592 | 11.611 | 0.00% | +35.93% | — | — | original |
| **`pyr53` (`-t 0`, whole, default)** | **134,269,696** | **8.398** | **−27.67%** | **−1.68%** | **70.7** | **101.3** | CLI |
| **`pyr53` (`-t 0`, whole, in-memory)** | **134,269,696** | **8.398** | **−27.67%** | **−1.68%** | **92.7** | **136.0** | in-memory |
| **`pyr53` (`-s -t 0`, strong)** | **133,681,612** | **8.362** | **−27.98%** | **−2.11%** | **68.3** | **88.5** | CLI |
| **`pyr53` (`-s -t 0`, strong, in-memory)** | **133,681,612** | **8.362** | **−27.98%** | **−2.11%** | **87.5** | **107.8** | in-memory |
| **`pyr53` (`-t 1024`, tiled)** | **134,435,020** | **8.409** | **−27.58%** | **−1.56%** | **73.2** | **107.2** | CLI |
| OpenJPEG 2.5.0 (J2K 5/3) | 136,560,104 | 8.542 | −26.43% | 0.00% | 3.05 | 3.60 | CLI |
| PALIC-2 (`.pln`, 288×288) | 136,578,873 | 8.543 | −26.42% | +0.01% | 67.6 | 84.4 | CLI |
| HALIC 0.7.2 *(closed-source binary)* | 136,999,031 | 8.569 | −26.20% | +0.32% | 76.3 | 43.7 | CLI |
| WebP 1.2.4 (`-lossless`) | 137,726,646 | 8.615 | −25.80% | +0.85% | 1.69 | 35.8 | CLI |
| HALIC 0.7.2 FAST *(closed-source binary)* | 142,460,850 | 8.911 | −23.25% | +4.32% | 107.9 | 49.3 | CLI |
| OpenJPH 0.9.0 (HTJ2K 5/3) | 146,355,278 | 9.154 | −21.16% | +7.17% | 16.6 | 43.9 | CLI |
| JPEG XL 0.7.0 (`-d 0 -e 1`) | 154,313,418 | 9.652 | −16.87% | +13.00% | 9.84 | 19.7 | CLI |
| JPEG XL 0.7.0 (`-d 0 -e 7`) | 123,303,402 | 7.712 | −33.57% | −9.71% | 0.38 | 5.71 | CLI |

Quick start:

```sh
make && make test
./pyr53 enc input.ppm output.p53
./pyr53 dec output.p53 restored.ppm
```

---

## Benchmarks & Methodology

- **Primary dataset (`train 59`):** 59 photographic RGB8 images (`127,901,170` pixels) — every 10th image (`ls color/*.pln | sort | awk 'NR%10==1'`) from the [CLIC 2020 Professional Train](https://compression.cc/) set as mirrored in [clic-palic2](https://github.com/vovach777/clic-palic2), unpacked losslessly to PPM P6 with `palic-2`. Reference row **PNG (as distributed)** is the exact byte sum of the original 59 PNG files in `professional_train_2020.zip` (`185,624,592 B`).
- **Secondary dataset (`valid 12`):** 12 images (`29,059,261` pixels) from CLIC 2020 Professional Validation (`PNG as distributed = 43,869,921 B`).
- **Machine:** Intel Xeon Platinum 8481C (L1d 48 KiB, L2 2 MiB), Linux x86_64, `g++ 12.2.0 -O3 -march=native -std=c++17`, **single-threaded**.
- **Measurement:**
  - All `CLI` rows time the full encode/decode process with files on disk (1 pass per image; pixel-exact lossless roundtrip verified for `pyr53` and `HALIC 0.7.2` — `59/59` and `12/12` `ok`, `0` failures).
  - `in-memory` rows use `./pyr53 bench -r 3` (best of 3 runs in RAM, excluding disk I/O).
  - `.p53` byte counts are **actual file sizes** including the 14-byte header and (for `-t 1024`) the `uint32_t` tile-length index.
  - Note: `libjxl` is Debian 12's packaged `0.7.0` (newer `0.11.x` was not built in this sandbox).

### Commands & Versions

- **`pyr53`**: `./pyr53 enc -t 0 in.ppm out.p53` / `./pyr53 dec out.p53 dec.ppm` (and `-t 1024`; in-memory via `./pyr53 bench`)
- **PALIC-2 (`.pln`)**: `palic-2-linux-x86_64-v3 c in.ppm out.pln` / `d out.pln dec.ppm` (from [clic-palic2](https://github.com/vovach777/clic-palic2), 288×288 tiles, per-tile FSE, no trained tables)
- **OpenJPEG `2.5.0`**: `opj_compress -i in.ppm -o out.j2k -threads 1` / `opj_decompress -i out.j2k -o dec.ppm -threads 1`
- **OpenJPH `0.9.0`**: `ojph_compress -i in.ppm -o out.j2c -reversible true` / `ojph_expand -i out.j2c -o dec.ppm`
- **JPEG XL `0.7.0`**: `cjxl in.ppm out.jxl -d 0 -e 1 --num_threads=0` (and `-e 7`) / `djxl out.jxl dec.ppm --num_threads=0`
- **WebP `1.2.4`**: `cwebp -lossless in.png -o out.webp` / `dwebp out.webp -ppm -o dec.ppm`
- **HALIC `0.7.2`** *(closed-source binary, Linux x64 AVX2 static)*: `HALIC_ENCODE_0.7.2` / `HALIC_DECODE_0.7.2` (and `FAST` binaries)

### Secondary Set: 12 CLIC 2020 Professional Valid (`29,059,261 px`, 1 thread)

| Codec | Bytes | bpp | vs PNG | vs J2K | enc MP/s | dec MP/s | Method |
|---|---:|---:|---:|---:|---:|---:|---|
| PNG (as distributed) | 43,869,921 | 12.077 | 0.00% | +32.61% | — | — | original |
| **`pyr53` (`-t 0`, default)** | **32,708,638** | **9.005** | **−25.44%** | **−1.13%** | **73.3** | **108.8** | CLI |
| **`pyr53` (`-t 0`, in-memory)** | **32,708,638** | **9.005** | **−25.44%** | **−1.13%** | **92.3** | **136.8** | in-memory |
| **`pyr53` (`-s -t 0`, strong)** | **32,537,004** | **8.957** | **−25.83%** | **−1.65%** | **69.6** | **89.5** | CLI |
| **`pyr53` (`-t 1024`, tiled)** | **32,744,692** | **9.015** | **−25.36%** | **−1.02%** | **73.8** | **108.2** | CLI |
| WebP 1.2.4 (`-lossless`) | 32,802,254 | 9.030 | −25.23% | −0.85% | 1.66 | 35.0 | CLI |
| HALIC 0.7.2 *(closed-source binary)* | 33,002,961 | 9.086 | −24.77% | −0.24% | 75.3 | 43.6 | CLI |
| PALIC-2 (`.pln`, 288×288) | 33,020,599 | 9.091 | −24.73% | −0.19% | 65.8 | 77.7 | CLI |
| OpenJPEG 2.5.0 (J2K 5/3) | 33,082,113 | 9.107 | −24.59% | 0.00% | 2.90 | 3.42 | CLI |
| HALIC 0.7.2 FAST *(closed-source binary)* | 34,598,579 | 9.525 | −21.13% | +4.58% | 106.7 | 49.2 | CLI |
| OpenJPH 0.9.0 (HTJ2K 5/3) | 35,530,574 | 9.782 | −19.01% | +7.40% | 16.4 | 44.2 | CLI |
| JPEG XL 0.7.0 (`-d 0 -e 1`) | 36,890,821 | 10.156 | −15.91% | +11.51% | 9.27 | 20.1 | CLI |
| JPEG XL 0.7.0 (`-d 0 -e 7`) | 30,015,198 | 8.263 | −31.58% | −9.27% | 0.36 | 6.17 | CLI |

---

### CLIC 2021, full set (585 images) — Ryzen 9 9900X

Single clean session on the whole CLIC 2020 Professional Train set (the set the upstream
benchmark calls CLIC2021): **585 images, 1363.9 Mpx, 4.09 GB**, one thread, `taskset`-pinned,
warm cache, every row verified pixel-exact (`585/585`). Reproduce with
[vovach777/Image-Compression-Benchmark](https://github.com/vovach777/Image-Compression-Benchmark);
the two-panel size/speed plot is
[`plot/CLIC2021.png`](https://github.com/vovach777/Image-Compression-Benchmark/blob/main/plot/CLIC2021.png).
All rows of this lab (`pyr53`, `PALIC`, `PALIC-2`, the `fNBLI` fork) were measured with
**clang++ 21.1.8 `-march=x86-64-v3`** builds in a single session on 2026-12-02 — one row after
another, so the seconds are comparable (the `fNBLI` row was re-measured after the fork gained
an AVX2 check, `bae8fc8`; its bytes did not change). Compressed sizes are byte-identical to earlier gcc and
`-march=native` builds (verified byte by byte on CLIC 2021); only the timings differ. The bench
also carries `fNBLI upstream (g++)` and `fNBLI fork (g++)` rows to separate the fork's gain from
the compiler's; this table keeps only the fastest of the three.

The set the upstream README calls **CLIC2021** (CLIC 2020 professional train,
`professional_train_2020_p6`, 585 images, 4.09 GB of PPM). Every row verified pixel-exact
(**585/585** in all 16 rows).

`585 files`, `1363.9 Mpx`, `4091.8 MB` of pixels, single thread, `taskset`-pinned, warm cache.

| Codec | Bytes | bpp | vs PNG | vs J2K | enc s | enc MP/s | dec s | dec MP/s | ok/total |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| fNBLI 0.4 (lab fork, clang) | 1337587020 | 7.8454 | -30.1% | -9.15% | 15.97 | 85.4 | 15.43 | 88.4 | 585/585 |
| JPEG XL -e7 | 1343487884 | 7.8800 | -29.8% | -8.75% | 714.06 | 1.9 | 141.54 | 9.6 | 585/585 |
| pyr53 -s -t 0 | 1444615807 | 8.4732 | -24.5% | -1.88% | 9.45 | 144.4 | 8.25 | 165.4 | 585/585 |
| pyr53 -t 0 | 1451438299 | 8.5132 | -24.2% | -1.42% | 9.15 | 149.1 | 7.12 | 191.7 | 585/585 |
| pyr53 -t 1024 | 1452934449 | 8.5220 | -24.1% | -1.32% | 9.45 | 144.3 | 7.45 | 183.1 | 585/585 |
| PALIC-2 .pln | 1471694037 | 8.6320 | -23.1% | -0.04% | 8.66 | 157.4 | 9.12 | 149.6 | 585/585 |
| OpenJPEG J2K 5/3 | 1472322726 | 8.6357 | -23.1% | +0.00% | 229.43 | 5.9 | 196.94 | 6.9 | 585/585 |
| HALIC 0.7.2 | 1473482676 | 8.6425 | -23.0% | +0.08% | 7.69 | 177.5 | 15.52 | 87.9 | 585/585 |
| WebP lossless | 1485361628 | 8.7122 | -22.4% | +0.89% | 564.92 | 2.4 | 258.04 | 5.3 | 585/585 |
| PALIC 1.0 | 1504813256 | 8.8262 | -21.4% | +2.21% | 17.67 | 77.2 | 19.46 | 70.1 | 585/585 |
| HALIC 0.7.2 FAST | 1537725512 | 9.0193 | -19.7% | +4.44% | 5.63 | 242.4 | 15.31 | 89.1 | 585/585 |
| OpenJPH HTJ2K | 1579715893 | 9.2656 | -17.5% | +7.29% | 22.50 | 60.6 | 11.86 | 115.0 | 585/585 |
| JPEG XL -e1 | 1654046545 | 9.7016 | -13.6% | +12.34% | 5.93 | 230.1 | 23.70 | 57.5 | 585/585 |
| PNG optipng -o2 | 1914067253 | 11.2267 | +0.0% | +30.00% | 2422.28 | 0.6 | 18.92 | 72.1 | 585/585 |

`pyr53 -t 0` is **1.42% smaller than OpenJPEG J2K and 24.2% smaller than PNG**, decoding at
**192 MP/s — 27.8x the J2K decoder and 2.2x HALIC 0.7.2**, while encoding at 149 MP/s. Only two
rows are smaller: `fNBLI` (-7.9% vs `pyr53`, 16.0 s to encode) and `JPEG XL -e7` (-7.4%,
714 s — 78x what `pyr53` needs). Against `PALIC-2` the margin is 1.4% of bytes with a 28%
faster decode.

## How It Works

```text
RGB8 / Gray8 (W × H)
  │
  ▼  RGB8: JPEG 2000 RCT (Y, U, V in int16)  |  Gray8: 1 plane int16 (no RCT)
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
              (tableLog ≤ 8) + raw LSB mantissa bits (no trained/static tables)
```

Where the speed and compression come from:
- **Zero left-neighbor dependencies in entropy coding:** every 2×2 quad of detail coefficients shares a single context class computed from the already-decoded coarser parent level (3×3 cross-smoothed across HL/LH/HH). All 4 corners of the quad decode in parallel across 4 independent FSE lanes from one shared table pointer, with signed un-zigzag pre-folded into each 32-bit decode-table entry.
- **Compact L1d in-place wavelet tail (`w * h <= 16384`):** at deep pyramid levels, strided row steps (`W << l`) hit 32–64 KiB power-of-two L1d set aliasing and TLB misses. Packing the plane into a dense L1d buffer with stride padding (`+8` samples on multiples of 64) cuts the lower-level 5/3 transform time roughly in half (microbenchmark: `78.1 → 38.3 µs` on `128×86`, `120.6 → 55.2 µs` on `128×128`) and improves overall in-memory decode speed (`150.5 → 155.6 MP/s` vs the prior strided baseline).
- **Area-bounded `e25` thumbnail coding (`w * h <= 4096`):** stopping the main pyramid by plane area keeps thumbnail size bounded at ≤ 8 KiB regardless of aspect ratio. Decomposing the thumbnail down to a single 2-byte DC via 5/3 + reversible integer Haar (works on arbitrary non-square rectangles) and coding zigzag magnitudes as 25 half-octave exponent symbols (`0..4` exact, higher values split into exponent + raw mantissa bits) keeps the FSE frequency header tiny (~12–15 B) and the decode table ≤ 1 KiB in L1d.
- **No trained or static tables:** every stream builds its own dynamic FSE table from the image/tile itself — zero corpus overfitting and zero static lookup bloat.

---

## Container Format (`.p53` v1)

All multi-byte integer fields are little-endian.

| Offset | Size | Field | Description |
|---|---:|---|---|
| `0` | 4 B | `magic` | `"P53\x01"` (RGB8, 3 channels) or `"P53G"` (Gray8, 1 channel) |
| `4` | 4 B | `width` | `uint32_t` image width (`>= 1`) |
| `8` | 4 B | `height` | `uint32_t` image height (`>= 1`) |
| `12` | 2 B | `tile_size` | `uint16_t`: `0` = whole image (no tile index); `> 0` = `TS × TS` independent tiles |
| `14` | `4 × nx × ny` B | `tile_sizes[]` | **Present only if `tile_size > 0`:** `uint32_t` byte length of each tile in row-major order (`nx = ceil(W/TS)`, `ny = ceil(H/TS)`) |
| `payload_offset` | … | `tiles[]` | Independent tile payload(s) in row-major order |

**Format version & compatibility:** byte `3` of the magic (`0x01` for RGB8, `'G'` for Gray8) identifies `.p53` v1. Decoders reject unknown version bytes. Any future bitstream change (e.g., 16-bit depth or alpha support) will bump the version byte.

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

`test_roundtrip` runs **673 automated checks** across both `RGB8` (`channels=3`) and `Gray8` (`channels=1`), odd/edge dimensions (`1×1`, `2×1`, `5×3`, `17×17`, `33×17`, `60×59`, `128×128`, `256×128`, `200×5`, `5×200`, `701×333`, `1001×776`), flat / gradient / high-entropy noise patterns, `tile_size = 0, 288, 512, 1024`, and `decode_tile()` random-access verification.

---

## CLI Reference

```sh
pyr53 enc [-t TILE_SIZE] [-s] input.{ppm,pgm,pnm} output.p53
pyr53 dec input.p53 output.{ppm,pgm,pnm}
pyr53 bench [-t TILE_SIZE] [-s] [-r REPS] file1.{ppm,pgm,pnm} [...]
```

- `-t N`: tile size in pixels (`0` = whole image with no tile index [default]; e.g. `-t 1024` adds only `+0.12%` size while enabling O(1) tile indexing and faster CLI decode via cache locality).
- `-s`, `--strong`: strong compression mode (raises detail FSE `tableLog` cap from `10` to `12`; saves `~0.44–0.52%` with zero `.p53` v1 format or decoder changes).
- `-r N`: benchmark repetitions per image (default `5`, reports best-of-N).

---

## C++17 Library API (`include/pyr53.h`)

```cpp
#include "pyr53.h"

// Encode whole image (tile_size = 0) or tiled with uint32 index (e.g. 1024); pass channels = 1 for Gray8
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

// Optional: release calling thread's cached scratch arena back to the OS
pyr53::release_thread_workspace();
```

See **[`docs/API.md`](docs/API.md)** for full C++17 library documentation (CMake integration, `decode_into()`, Gray8, thread-safety, and the `thread_local` `RawArena` memory model).

---

## Current Limitations

- **8-bit RGB & Grayscale:** RGBA (alpha), 10–16 bit depths, and chroma subsampling are not supported in v1.
- **Single-threaded CLI/API:** encoding and decoding currently run on 1 thread. Tiled `.p53` files (`-t 1024` / `-t 512`) already include the `uint32_t` tile-length index and `decode_tile()` API so callers can decode tiles in parallel across threads.
- **CLI I/O:** the standalone CLI reads/writes binary PPM (`P6`) and PGM (`P5`).

---

## Origin & Related Repositories

`pyr53` was developed in the [vovach777](https://github.com/vovach777) compression research lab alongside:
- [llcomp](https://github.com/vovach777/llcomp) — lossless image compression research & prototypes
- [plt2](https://github.com/vovach777/plt2) — PALIC-2 lossless codec
- [clic-palic2](https://github.com/vovach777/clic-palic2) — CLIC 2020 professional corpus mirror in `.pln`
- [Image-Compression-Benchmark](https://github.com/vovach777/Image-Compression-Benchmark) — Linux single-threaded benchmark runner used for the CLIC 2021 numbers above

---

## License

- `pyr53` (`include/`, `src/`, `tests/`, build files): **MIT License** — see [`LICENSE`](LICENSE).
- Vendored Finite State Entropy (`third_party/fse/`): **BSD 2-Clause License** (Copyright Yann Collet) — see [`third_party/fse/LICENSE`](third_party/fse/LICENSE).
