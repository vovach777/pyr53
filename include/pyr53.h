#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pyr53 {

// File header for the .p53 v1 format:
//   [0..3]   magic: "P53\x01" (RGB8, 3 channels) or "P53G" (Gray8, 1 channel)
//   [4..7]   uint32_t width  (little-endian)
//   [8..11]  uint32_t height (little-endian)
//   [12..13] uint16_t tile_size (little-endian; 0 = whole image, no tile index)
//   If tile_size > 0:
//     nx = (width  + tile_size - 1) / tile_size
//     ny = (height + tile_size - 1) / tile_size
//     [14 .. 14 + 4*nx*ny - 1]  nx*ny uint32_t LE tile payload byte lengths
//   Followed by tile payload(s) in row-major order.
struct Header {
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t tile_size = 0;
    uint8_t  channels = 3; // 3 = RGB8 ("P53\x01"), 1 = Gray8 ("P53G")
    uint32_t nx = 1;
    uint32_t ny = 1;
    size_t payload_offset = 14;
    std::vector<uint32_t> tile_sizes; // empty when tile_size == 0
};

struct Timing {
    double xform_s = 0.0;
    double entropy_s = 0.0;
};

// Parse header and (if tiled) the uint32 tile index. Returns false on invalid/truncated data.
bool parse_header(const uint8_t* data, size_t size, Header& out);

// Lossless 8-bit encode (channels = 3 for RGB8, 1 for Gray8).
//   tile_size == 0 encodes whole image as a single tile with no index.
//   strong == true enables higher FSE tableLog (up to 12 vs 10) for ~0.4-0.5% smaller files (.p53 v1 compatible).
std::vector<uint8_t> encode(const uint8_t* pixels, uint32_t width, uint32_t height,
                            uint16_t tile_size = 0, Timing* timing = nullptr,
                            bool strong = false, uint8_t channels = 3);

// Lossless decode into caller-provided buffer (must hold width*height*hdr.channels bytes).
// Throws std::runtime_error on malformed input or insufficient capacity.
void decode_into(const uint8_t* data, size_t size, uint8_t* out, size_t out_cap,
                 uint32_t& width, uint32_t& height, Timing* timing = nullptr);

// Lossless decode of full image (RGB8 or Gray8 according to header). Throws std::runtime_error on malformed input.
std::vector<uint8_t> decode(const uint8_t* data, size_t size,
                            uint32_t& width, uint32_t& height, Timing* timing = nullptr);

// Random-access decode of a single tile (0 <= tile_idx < hdr.nx * hdr.ny) into out (tw*th*hdr.channels bytes).
// Works for both tiled (O(1) lookup via tile_sizes) and whole-image (tile_idx == 0) streams.
bool decode_tile(const uint8_t* data, size_t size, const Header& hdr, uint32_t tile_idx,
                 std::vector<uint8_t>& out, uint32_t& tw, uint32_t& th);

// Release the calling thread's cached scratch arena back to the OS.
// Optional: useful for long-lived worker threads after processing an unusually large image.
void release_thread_workspace() noexcept;

} // namespace pyr53
