# pyr53

Fast, standalone lossless RGB8 image codec based on reversible integer 5/3 wavelet lifting, L1d in-place pyramid tail, parent-smoothed 2×2 quad context 4-lane FSE4 (`QUADCTX=1`), and zero-table `e25` dynamic FSE4 thumbnail coding.

## Format (`.p53` v1)

- **Header (14 bytes):**
  - `magic[4]` = `"P53\x01"`
  - `uint32_t width` (little-endian)
  - `uint32_t height` (little-endian)
  - `uint16_t tile_size` (little-endian)
- **Whole-image mode (`tile_size == 0`, default):** no tile index; single tile payload immediately follows byte 14.
- **Tiled mode (`tile_size > 0`, e.g. `-t 1024` or `-t 512`):**
  - Grid: `nx = (width + tile_size - 1) / tile_size`, `ny = (height + tile_size - 1) / tile_size`.
  - Immediately after byte 14: `nx * ny` little-endian `uint32_t` tile payload lengths (random-access / parallel decode index).
  - Followed by `nx * ny` independent tile payloads in row-major order.
- **Per-tile coding:**
  1. Reversible Color Transform (JPEG 2000 RCT: `Y = (R+2G+B)>>2`, `U = B-G`, `V = R-G`).
  2. Reversible integer 5/3 wavelet pyramid (`int16`, AVX2 + portable scalar fallback). Once plane area `w * h <= 16384` (≤ 32 KiB), remaining levels run in a compact L1d in-place buffer. Main pyramid stops when `w * h <= 4096` (≤ 8 KiB) or `min(w, h) <= 4` (max 8 levels).
  3. **Detail subbands:** 3×3-smoothed parent activity map → 1 context class per 2×2 quad (`4/6/8` classes) → 4-lane dynamic FSE4 (`tableLog <= 10`, `unzz16` folded into decode table).
  4. **LL thumbnail (`w * h <= 4096`):** 5/3 down to `min(w, h) <= 4` + reversible integer Haar to `1×1` + 2-byte DC + 25-symbol half-octave exponent alphabet `e25` in 1-class 4-lane dynamic FSE4 (`tableLog <= 8`) + raw LSB mantissa bits. Zero static tables, zero MED.

## Build & Test

```sh
make
make test
```

Or with CMake:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Portable scalar-only build (no AVX2):

```sh
make OPT="-O3 -DPYR53_SCALAR_ONLY" clean test
```

## CLI Usage

```sh
./pyr53 enc input.ppm output.p53          # whole image, no tile index (default)
./pyr53 enc -t 1024 input.ppm output.p53  # 1024x1024 tiles with uint32 tile index
./pyr53 dec output.p53 restored.ppm
./pyr53 bench -r 5 path/to/*.ppm
./pyr53 bench -t 1024 -r 5 path/to/*.ppm
```

## Benchmarks (12 CLIC valid, 1 thread AVX2, Xeon 8481C)

| Codec / Mode | Bytes | bpp | vs OpenJPEG J2K | enc MP/s | dec MP/s |
|---|---:|---:|---:|---:|---:|
| **pyr53 (whole, default)** | **32,708,602** | **9.005** | **−1.13%** | **~100** | **~155** |
| **pyr53 (`-t 1024`)** | **32,744,596** | **9.015** | **−1.02%** | **~89** | **~139** |
| **pyr53 (`-t 512`)** | 32,906,422 | 9.059 | −0.53% | ~78 | ~115 |
| PALIC-2 (`.pln`, 288×288) | 33,020,599 | 9.090 | −0.19% | 125.7 | 142.0 |
| OpenJPEG (J2K 5/3) | 33,083,133 | 9.108 | 0.00% | 2.9 | 3.4 |
| OpenJPH 0.9 (HTJ2K 5/3) | 35,530,574 | 9.782 | +7.40% | 21.1 | 52.5 |
