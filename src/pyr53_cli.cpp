// pyr53_cli.cpp - CLI tool for pyr53 lossless RGB8/Gray8 codec (enc / dec / bench).
#include "pyr53.h"
#include "hugebuf.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static bool parse_pnm_buf(const uint8_t* data, size_t size, uint32_t& W, uint32_t& H,
                          uint8_t& channels, const uint8_t*& pixels) {
    size_t pos = 0;
    auto skip_ws = [&]() {
        while (pos < size) {
            if (data[pos] == '#') { while (pos < size && data[pos] != '\n') ++pos; }
            else if (data[pos] == ' ' || data[pos] == '\t' || data[pos] == '\r' || data[pos] == '\n') ++pos;
            else break;
        }
    };
    auto read_u32 = [&](uint32_t& out) -> bool {
        skip_ws();
        if (pos >= size || data[pos] < '0' || data[pos] > '9') return false;
        uint32_t v = 0;
        while (pos < size && data[pos] >= '0' && data[pos] <= '9') { v = v * 10u + uint32_t(data[pos++] - '0'); }
        out = v; return true;
    };
    if (size < 3 || data[0] != 'P') return false;
    if (data[1] == '6') channels = 3;
    else if (data[1] == '5') channels = 1;
    else return false;
    pos = 2;
    uint32_t mx = 0;
    if (!read_u32(W) || !read_u32(H) || !read_u32(mx) || mx != 255) return false;
    if (pos >= size) return false;
    ++pos; // single whitespace byte after maxval
    const size_t need = size_t(W) * size_t(H) * size_t(channels);
    if (size - pos < need) return false;
    pixels = data + pos;
    return true;
}

static bool load_pnm(const char* path, uint32_t& W, uint32_t& H,
                     uint8_t& channels, std::vector<uint8_t>& pixels) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END); size_t sz = size_t(ftell(f)); fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> raw(sz);
    bool rd = fread(raw.data(), 1, sz, f) == sz;
    fclose(f);
    if (!rd) return false;
    const uint8_t* px = nullptr;
    if (!parse_pnm_buf(raw.data(), raw.size(), W, H, channels, px)) return false;
    pixels.assign(px, px + size_t(W) * size_t(H) * size_t(channels));
    return true;
}

static bool save_pnm(const char* path, uint32_t W, uint32_t H,
                     uint8_t channels, const uint8_t* pixels) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "%s\n%u %u\n255\n", channels == 1 ? "P5" : "P6", W, H);
    const size_t nbytes = size_t(W) * size_t(H) * size_t(channels);
    bool ok = fwrite(pixels, 1, nbytes, f) == nbytes;
    fclose(f);
    return ok;
}

static void usage() {
    fprintf(stderr,
        "Usage:\n"
        "  pyr53 enc [-t TILE_SIZE] [-s] input.{ppm,pgm,pnm} output.p53\n"
        "  pyr53 dec input.p53 output.{ppm,pgm,pnm}\n"
        "  pyr53 bench [-t TILE_SIZE] [-s] [-r REPS] file1.{ppm,pgm,pnm} [...]\n"
        "Options:\n"
        "  -t N   Tile size (0 = whole image, no tile index [default]; e.g. 512, 1024)\n"
        "  -s     Strong compression mode (FSE tableLog <= 12; 100%% .p53 v1 compatible)\n"
        "  -r N   Benchmark repetitions per image (default 5, best-of-N)\n");
}

int main(int argc, char** argv) {
    if (argc < 2) { usage(); return 1; }
    std::string cmd = argv[1];
    uint16_t tile_size = 0;
    int reps = 5;
    bool strong = false;
    std::vector<const char*> args;
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) { tile_size = uint16_t(atoi(argv[++i])); }
        else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) { reps = std::max(1, atoi(argv[++i])); }
        else if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--strong") == 0) { strong = true; }
        else args.push_back(argv[i]);
    }

    if (cmd == "enc") {
        if (args.size() != 2) { usage(); return 1; }
        uint32_t W = 0, H = 0;
        uint8_t channels = 3;
        pyr53::Timing tm;
        std::vector<uint8_t> out;
#ifdef __linux__
        pyr53::MmapFile mf;
        const uint8_t* px = nullptr;
        if (mf.open_ro(args[0]) && parse_pnm_buf(mf.data(), mf.size(), W, H, channels, px)) {
            out = pyr53::encode(px, W, H, tile_size, &tm, strong, channels);
        } else
#endif
        {
            std::vector<uint8_t> pixels;
            if (!load_pnm(args[0], W, H, channels, pixels)) { fprintf(stderr, "Failed to read PPM/PGM: %s\n", args[0]); return 1; }
            out = pyr53::encode(pixels.data(), W, H, tile_size, &tm, strong, channels);
        }
        FILE* f = fopen(args[1], "wb");
        if (!f || fwrite(out.data(), 1, out.size(), f) != out.size()) { fprintf(stderr, "Failed to write: %s\n", args[1]); return 1; }
        fclose(f);
        printf("%s -> %s: %ux%ux%u, %zu bytes (%.4f bpp), %.1f MP/s\n",
               args[0], args[1], W, H, unsigned(channels), out.size(), 8.0 * out.size() / (double(W) * H),
               (double(W) * H / 1e6) / (tm.xform_s + tm.entropy_s));
        return 0;
    }

    if (cmd == "dec") {
        if (args.size() != 2) { usage(); return 1; }
        const uint8_t* in_ptr = nullptr;
        size_t in_sz = 0;
        std::vector<uint8_t> fallback_buf;
#ifdef __linux__
        pyr53::MmapFile mf;
        if (mf.open_ro(args[0])) {
            in_ptr = mf.data(); in_sz = mf.size();
        } else
#endif
        {
            FILE* f = fopen(args[0], "rb");
            if (!f) { fprintf(stderr, "Failed to open: %s\n", args[0]); return 1; }
            fseek(f, 0, SEEK_END); in_sz = size_t(ftell(f)); fseek(f, 0, SEEK_SET);
            fallback_buf.resize(in_sz);
            if (fread(fallback_buf.data(), 1, in_sz, f) != in_sz) { fclose(f); return 1; }
            fclose(f);
            in_ptr = fallback_buf.data();
        }
        pyr53::Header hdr;
        if (!pyr53::parse_header(in_ptr, in_sz, hdr)) { fprintf(stderr, "Invalid .p53 header: %s\n", args[0]); return 1; }
        pyr53::HugeBuf<uint8_t> pixels;
        pixels.resize(size_t(hdr.width) * size_t(hdr.height) * size_t(hdr.channels));
        uint32_t W = 0, H = 0; pyr53::Timing tm;
        pyr53::decode_into(in_ptr, in_sz, pixels.data(), pixels.size(), W, H, &tm);
        if (!save_pnm(args[1], W, H, hdr.channels, pixels.data())) { fprintf(stderr, "Failed to write PPM/PGM: %s\n", args[1]); return 1; }
        printf("%s -> %s: %ux%ux%u, %.1f MP/s\n", args[0], args[1], W, H, unsigned(hdr.channels),
               (double(W) * H / 1e6) / (tm.xform_s + tm.entropy_s));
        return 0;
    }

    if (cmd == "bench") {
        if (args.empty()) { usage(); return 1; }
        double tot_mp = 0, tot_exf = 0, tot_een = 0, tot_dxf = 0, tot_den = 0;
        size_t tot_bytes = 0; int bad = 0;
        for (const char* path : args) {
            uint32_t W = 0, H = 0; uint8_t channels = 3; std::vector<uint8_t> pixels;
            if (!load_pnm(path, W, H, channels, pixels)) { fprintf(stderr, "Skip unreadable: %s\n", path); continue; }
            double exf = 1e9, een = 1e9, dxf = 1e9, den = 1e9;
            std::vector<uint8_t> enc, dec; uint32_t dw = 0, dh = 0;
            for (int r = 0; r < reps; ++r) {
                pyr53::Timing te, td;
                enc = pyr53::encode(pixels.data(), W, H, tile_size, &te, strong, channels);
                dec = pyr53::decode(enc.data(), enc.size(), dw, dh, &td);
                exf = std::min(exf, te.xform_s); een = std::min(een, te.entropy_s);
                dxf = std::min(dxf, td.xform_s); den = std::min(den, td.entropy_s);
            }
            bool ok = (dw == W && dh == H && dec == pixels);
            if (!ok) bad++;
            double mp = double(W) * H / 1e6;
            const char* name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
            printf("%-28s %4ux%-4ux%u %9zu B  %.4f bpp ok=%d | enc %5.1f MP/s | dec %5.1f MP/s\n",
                   name, W, H, unsigned(channels), enc.size(), 8.0 * enc.size() / (double(W) * H), int(ok),
                   mp / (exf + een), mp / (dxf + den));
            tot_mp += mp; tot_bytes += enc.size();
            tot_exf += exf; tot_een += een; tot_dxf += dxf; tot_den += den;
        }
        if (args.size() > 1) {
            printf("TOTAL (tile=%u, bad=%d): %zu B (%.4f bpp) | enc %.1f MP/s (xf %.1f + ent %.1f ms) | dec %.1f MP/s (ent %.1f + xf %.1f ms)\n",
                   tile_size, bad, tot_bytes, 8.0 * tot_bytes / (tot_mp * 1e6),
                   tot_mp / (tot_exf + tot_een), tot_exf * 1e3, tot_een * 1e3,
                   tot_mp / (tot_dxf + tot_den), tot_den * 1e3, tot_dxf * 1e3);
        }
        return bad ? 2 : 0;
    }

    usage();
    return 1;
}
