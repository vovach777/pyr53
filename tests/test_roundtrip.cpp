// test_roundtrip.cpp - Automated roundtrip, odd/edge sizes, and random-access tile index verification.
#include "pyr53.h"
#include <cstdio>
#include <cstdint>
#include <vector>

static std::vector<uint8_t> make_pattern(uint32_t W, uint32_t H, int mode) {
    std::vector<uint8_t> rgb(size_t(W) * H * 3);
    uint32_t rng = 0x12345678u ^ (W * 131u + H * 977u + uint32_t(mode) * 17u);
    auto next = [&]() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; };
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint8_t r, g, b;
            if (mode == 0) { r = g = b = 128; } // flat
            else if (mode == 1) { // smooth gradient + edges
                r = uint8_t((x * 3 + y * 2) & 255);
                g = uint8_t(((x ^ y) * 5) & 255);
                b = uint8_t((x + y * 7 + ((x / 17) & 1) * 90) & 255);
            } else { // high-entropy noise (triggers >1023 escapes)
                uint32_t v = next();
                r = uint8_t(v); g = uint8_t(v >> 8); b = uint8_t(v >> 16);
            }
            size_t off = (size_t(y) * W + x) * 3;
            rgb[off] = r; rgb[off + 1] = g; rgb[off + 2] = b;
        }
    }
    return rgb;
}

int main() {
    struct Size { uint32_t w, h; };
    const Size sizes[] = {
        {1,1}, {2,1}, {1,2}, {5,3}, {17,17}, {33,17}, {60,59},
        {64,64}, {128,128}, {256,128}, {200,5}, {5,200}, {701,333}, {1001,776}
    };
    const uint16_t tiles[] = {0, 288, 512, 1024};
    int checks = 0;

    for (auto s : sizes) {
        for (int mode = 0; mode < 3; ++mode) {
            auto rgb = make_pattern(s.w, s.h, mode);
            for (uint16_t ts : tiles) {
              for (bool strong : {false, true}) {
                auto enc = pyr53::encode(rgb.data(), s.w, s.h, ts, nullptr, strong);
                pyr53::Header hdr;
                if (!pyr53::parse_header(enc.data(), enc.size(), hdr)) {
                    fprintf(stderr, "FAIL parse_header %ux%u mode=%d ts=%u\n", s.w, s.h, mode, ts);
                    return 1;
                }
                if (ts == 0 && !hdr.tile_sizes.empty()) {
                    fprintf(stderr, "FAIL expected no index when ts=0\n"); return 1;
                }
                if (ts > 0 && hdr.tile_sizes.size() != size_t(hdr.nx) * hdr.ny) {
                    fprintf(stderr, "FAIL bad tile index count\n"); return 1;
                }
                uint32_t dw = 0, dh = 0;
                auto dec = pyr53::decode(enc.data(), enc.size(), dw, dh);
                if (dw != s.w || dh != s.h || dec != rgb) {
                    fprintf(stderr, "FAIL roundtrip %ux%u mode=%d ts=%u\n", s.w, s.h, mode, ts);
                    return 1;
                }
                // Verify random-access decode_tile on last tile
                uint32_t last_idx = hdr.nx * hdr.ny - 1;
                std::vector<uint8_t> trgb; uint32_t tw = 0, th = 0;
                if (!pyr53::decode_tile(enc.data(), enc.size(), hdr, last_idx, trgb, tw, th)) {
                    fprintf(stderr, "FAIL decode_tile %ux%u ts=%u\n", s.w, s.h, ts); return 1;
                }
                uint32_t tx = last_idx % hdr.nx, ty = last_idx / hdr.nx;
                uint32_t x0 = ts ? tx * ts : 0, y0 = ts ? ty * ts : 0;
                for (uint32_t y = 0; y < th; ++y) {
                    for (uint32_t x = 0; x < tw * 3; ++x) {
                        if (trgb[size_t(y) * tw * 3 + x] != rgb[(size_t(y0 + y) * s.w + x0) * 3 + x]) {
                            fprintf(stderr, "FAIL decode_tile pixel mismatch %ux%u ts=%u\n", s.w, s.h, ts);
                            return 1;
                        }
                    }
                }
                ++checks;
              }
            }
        }
    }
    printf("ALL %d ROUNDTRIP + TILE RANDOM-ACCESS CHECKS PASSED!\n", checks);
    return 0;
}
