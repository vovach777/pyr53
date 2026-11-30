# pyr53 C++17 Library API Reference

Header: [`include/pyr53.h`](../include/pyr53.h) · Namespace: `pyr53` · License: MIT (+ BSD-2-Clause for `third_party/fse/`).

## Integration

### CMake
Add the repository (via `add_subdirectory` or `FetchContent`) and link against `pyr53_lib`:

```cmake
add_subdirectory(pyr53)
target_link_libraries(my_app PRIVATE pyr53_lib)
```

CMake options:
- `PYR53_NATIVE=ON` (default): builds with `-O3 -march=native` (enables AVX2 on x86_64).
- `PYR53_SCALAR_ONLY=OFF` (default): set `ON` for portable scalar-only builds (bit-identical output to AVX2).

### Manual Build (`g++` / `clang++`)
Compile `src/pyr53.cpp` together with the 6 vendored C files in `third_party/fse/`:
```sh
g++ -O3 -march=native -std=c++17 -DFSEU16_MAX_SYMBOL_VALUE=1023 \
    -Iinclude -Isrc -Ithird_party/fse \
    my_app.cpp src/pyr53.cpp third_party/fse/*.c -o my_app
```

---

## Types

### `pyr53::Header`
Parsed `.p53` v1 stream header and optional tile-length index.

| Field | Type | Description |
|---|---|---|
| `width` | `uint32_t` | Image width in pixels (`>= 1`). |
| `height` | `uint32_t` | Image height in pixels (`>= 1`). |
| `tile_size` | `uint16_t` | `0` = whole-image stream (no tile index); `> 0` = independent `tile_size × tile_size` tiles. |
| `channels` | `uint8_t` | `3` = RGB8 (`"P53\x01"`), `1` = Gray8 (`"P53G"`). |
| `nx`, `ny` | `uint32_t` | Tile grid dimensions (`1 × 1` when `tile_size == 0`, else `ceil(width / tile_size) × ceil(height / tile_size)`). |
| `payload_offset` | `size_t` | Byte offset where tile payloads start (`14` if `tile_size == 0`, else `14 + 4 * nx * ny`). |
| `tile_sizes` | `std::vector<uint32_t>` | Empty if `tile_size == 0`; otherwise `nx * ny` tile byte lengths in row-major order. |

### `pyr53::Timing`
Optional breakdown returned when a non-null `Timing*` pointer is passed:
- `double xform_s`: time in seconds spent in RCT/`irct` + 5/3 wavelet pyramid.
- `double entropy_s`: time in seconds spent in context modeling + 4-lane FSE.

---

## Functions

### `parse_header`
```cpp
bool parse_header(const uint8_t* data, size_t size, Header& out);
```
Parses the 14-byte header and (if `tile_size > 0`) validates and reads the `uint32_t` tile-length table. Returns `false` on unknown magic/version, zero dimensions, or truncated input. Never throws on invalid input.

### `encode`
```cpp
std::vector<uint8_t> encode(const uint8_t* pixels, uint32_t width, uint32_t height,
                            uint16_t tile_size = 0, Timing* timing = nullptr,
                            bool strong = false, uint8_t channels = 3);
```
Encodes tightly packed 8-bit pixels (`width * height * channels` bytes, row-major, interleaved RGB for `channels == 3` or 8-bit grayscale for `channels == 1`).
- `tile_size`: `0` encodes the whole image as one tile with no index; `> 0` (e.g. `1024` or `512`) splits into independent tiles with a `uint32_t` random-access index.
- `strong`: `true` raises detail FSE `tableLog` cap from `10` to `12` (`~0.4–0.5%` smaller files, 100% `.p53` v1 decoder compatible).
- Throws `std::runtime_error` if `pixels == nullptr`, `width == 0`, `height == 0`, or `channels` is not `1` or `3`.

### `decode`
```cpp
std::vector<uint8_t> decode(const uint8_t* data, size_t size,
                            uint32_t& width, uint32_t& height, Timing* timing = nullptr);
```
Decodes a complete `.p53` stream into a newly allocated `std::vector<uint8_t>` of size `width * height * hdr.channels`. To know `channels` beforehand, call `parse_header()`. Throws `std::runtime_error` on malformed or truncated data.

### `decode_into`
```cpp
void decode_into(const uint8_t* data, size_t size, uint8_t* out, size_t out_cap,
                 uint32_t& width, uint32_t& height, Timing* timing = nullptr);
```
Decodes directly into a caller-provided buffer `out` (avoiding output allocation and zero-fill). `out_cap` must be at least `hdr.width * hdr.height * hdr.channels` bytes. Throws `std::runtime_error` on invalid header, malformed bitstream, or insufficient `out_cap`.

```cpp
pyr53::Header hdr;
if (pyr53::parse_header(buf.data(), buf.size(), hdr)) {
    std::vector<uint8_t> out(size_t(hdr.width) * hdr.height * hdr.channels);
    uint32_t w = 0, h = 0;
    pyr53::decode_into(buf.data(), buf.size(), out.data(), out.size(), w, h);
}
```

### `decode_tile`
```cpp
bool decode_tile(const uint8_t* data, size_t size, const Header& hdr, uint32_t tile_idx,
                 std::vector<uint8_t>& out, uint32_t& tw, uint32_t& th);
```
Decodes a single tile `0 <= tile_idx < hdr.nx * hdr.ny` in O(1) using `hdr.tile_sizes` into `out` (`tw * th * hdr.channels` bytes). Works for both tiled streams and whole-image streams (`tile_idx == 0`). Returns `false` if `tile_idx` is out of range or the stream is truncated; throws `std::runtime_error` if the tile payload itself is corrupted.

Because tiles are independent and workspace memory is `thread_local`, callers can decode multiple tiles of the same image concurrently across threads:
```cpp
pyr53::Header hdr;
pyr53::parse_header(stream.data(), stream.size(), hdr);
// Safe to run in parallel for tile_idx = 0 .. hdr.nx * hdr.ny - 1
// (each worker thread uses its own thread_local workspace).
```

### `release_thread_workspace`
```cpp
void release_thread_workspace() noexcept;
```
Frees the calling thread's cached `thread_local` scratch arena (`RawArena`) and auxiliary buffers back to the OS immediately. Subsequent `encode`/`decode`/`decode_tile` calls on the same thread transparently reallocate on demand.

---

## Thread-Safety & Memory Model

- **Thread-safe without locks:** all public functions are reentrant and safe to call concurrently from multiple threads with no global mutable state or mutexes.
- **Per-thread reusable arena (`thread_local`):** `encode`, `decode`, `decode_into`, and `decode_tile` share a single `thread_local` scratch workspace per thread backed by a 64-byte-aligned `RawArena` (`mmap` + `MADV_HUGEPAGE` on Linux for allocations ≥ 2 MiB, `mmap(MAP_ANON)` on macOS, `VirtualAlloc` on Windows, aligned `operator new` fallback).
- **High-water-mark reuse:** the arena grows only when a larger tile/image is processed (`bytes > capacity`), eliminating repeated OS page faults and `memset` overhead across sequential frames or tiles.
- **Automatic cleanup:** the workspace is released automatically when a thread exits. Long-lived worker threads that occasionally process very large images and then sit idle can call `pyr53::release_thread_workspace()` to return peak memory immediately.
