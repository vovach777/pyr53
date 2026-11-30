// test_roundtrip.cpp - Automated roundtrip, odd/edge sizes, and random-access tile index verification (RGB8 + Gray8).
#include "pyr53.h"
#include <cstdio>
#include <cstdint>
#include <vector>

static std::vector<uint8_t> make_pattern(uint32_t W, uint32_t H, uint8_t channels, int mode) {
    std::vector<uint8_t> px(size_t(W) * H * channels);
    uint32_t rng = 0x12345678u ^ (W * 131u + H * 977u + uint32_t(mode) * 17u + uint32_t(channels) * 53u);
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
            size_t off = (size_t(y) * W + x) * channels;
            if (channels == 1) {
                px[off] = g;
            } else {
                px[off] = r; px[off + 1] = g; px[off + 2] = b;
            }
        }
    }
    return px;
}

int main() {
    struct Size { uint32_t w, h; };
    const Size sizes[] = {
        {1,1}, {2,1}, {1,2}, {5,3}, {17,17}, {33,17}, {60,59},
        {64,64}, {128,128}, {256,128}, {200,5}, {5,200}, {701,333}, {1001,776}
    };
    const uint16_t tiles[] = {0, 288, 512, 1024};
    const uint8_t chs[] = {3, 1};
    int checks = 0;

    for (uint8_t ch : chs) {
      for (auto s : sizes) {
        for (int mode = 0; mode < 3; ++mode) {
            auto px = make_pattern(s.w, s.h, ch, mode);
            for (uint16_t ts : tiles) {
              for (bool strong : {false, true}) {
                auto enc = pyr53::encode(px.data(), s.w, s.h, ts, nullptr, strong, ch);
                pyr53::Header hdr;
                if (!pyr53::parse_header(enc.data(), enc.size(), hdr) || hdr.channels != ch) {
                    fprintf(stderr, "FAIL parse_header %ux%ux%u mode=%d ts=%u\n", s.w, s.h, unsigned(ch), mode, ts);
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
                if (dw != s.w || dh != s.h || dec != px) {
                    fprintf(stderr, "FAIL roundtrip %ux%ux%u mode=%d ts=%u strong=%d\n",
                            s.w, s.h, unsigned(ch), mode, ts, int(strong));
                    return 1;
                }
                // Verify random-access decode_tile on last tile
                uint32_t last_idx = hdr.nx * hdr.ny - 1;
                std::vector<uint8_t> tpx; uint32_t tw = 0, th = 0;
                if (!pyr53::decode_tile(enc.data(), enc.size(), hdr, last_idx, tpx, tw, th)) {
                    fprintf(stderr, "FAIL decode_tile %ux%ux%u ts=%u\n", s.w, s.h, unsigned(ch), ts); return 1;
                }
                uint32_t tx = last_idx % hdr.nx, ty = last_idx / hdr.nx;
                uint32_t x0 = ts ? tx * ts : 0, y0 = ts ? ty * ts : 0;
                for (uint32_t y = 0; y < th; ++y) {
                    for (uint32_t x = 0; x < tw * ch; ++x) {
                        if (tpx[size_t(y) * tw * ch + x] != px[(size_t(y0 + y) * s.w + x0) * ch + x]) {
                            fprintf(stderr, "FAIL decode_tile pixel mismatch %ux%ux%u ts=%u\n",
                                    s.w, s.h, unsigned(ch), ts);
                            return 1;
                        }
                    }
                }
                ++checks;
              }
            }
        }
      }
    }
    // Verify release_thread_workspace() safely frees and reallocates on subsequent calls
    pyr53::release_thread_workspace();
    {
        auto px = make_pattern(257, 131, 3, 1);
        auto enc = pyr53::encode(px.data(), 257, 131, 128, nullptr, true, 3);
        pyr53::release_thread_workspace();
        uint32_t dw = 0, dh = 0;
        auto dec = pyr53::decode(enc.data(), enc.size(), dw, dh);
        if (dw != 257 || dh != 131 || dec != px) {
            fprintf(stderr, "FAIL post-release roundtrip\n");
            return 1;
        }
        pyr53::release_thread_workspace();
        ++checks;
    }
    printf("ALL %d ROUNDTRIP + TILE RANDOM-ACCESS CHECKS PASSED!\n", checks);
    return 0;
}
