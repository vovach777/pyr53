// pyr53.cpp - Clean standalone lossless image codec (base v3):
//   - RCT + reversible integer 5/3 wavelet (AVX2 + portable scalar fallback)
//   - Compact L1d in-place 5/3 tail when plane area w*h <= 16384 (<= 32 KiB)
//   - Main detail bands: QUADCTX=1 (8 parent-smoothed 2x2 quad classes, TL <= 10, 4-lane dynamic FSE4)
//   - LL thumbnail (w*h <= 4096): 5/3(<=4) + integer Haar(->1x1) + 2B DC + e25 1-class dynamic FSE4 (TL <= 8) + raw mantissas
//   - Container .p53 v1 ("P53\x01"): default whole-image (tile_size=0, no index); tiled (tile_size>0) with uint32 tile-length index.

#include "pyr53.h"
#include "xf16.h"
#include "hugebuf.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

extern "C" {
#define FSE_STATIC_LINKING_ONLY
#include "fse.h"
size_t FSE_buildCTableU16(FSE_CTable* ct, const short* normalizedCounter, unsigned maxSymbolValue, unsigned tableLog);
}

namespace pyr53 {
namespace {

static constexpr uint8_t kMagicRGB[4]  = {'P', '5', '3', 1};
static constexpr uint8_t kMagicGray[4] = {'P', '5', '3', 'G'};
static constexpr size_t  kL1Area   = 16384u; // <= 32 KiB/plane int16 -> compact L1d in-place
static constexpr size_t  kMaxLLArea = 4096u; // <=  8 KiB/plane int16 -> stop main pyramid
static constexpr int     kMaxCtx   = 8;
static constexpr unsigned kDetailMaxTL = 10;
static constexpr unsigned kLLMaxTL     = 8;

static inline double now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static inline uint32_t bwv(uint32_t v) { return v ? 32u - uint32_t(__builtin_clz(v)) : 0u; }
static inline uint16_t zz16(int16_t v) { return uint16_t((int32_t(v) << 1) ^ (int32_t(v) >> 15)); }
static inline int16_t  unzz16(uint16_t z) { return int16_t((z >> 1) ^ -int32_t(z & 1)); }
static inline int      iabs16(int16_t v) { return v < 0 ? -int(v) : int(v); }

static inline void put_u16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
static inline void put_u32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v >> 16); p[3] = uint8_t(v >> 24);
}
static inline uint16_t get_u16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
static inline uint32_t get_u32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

struct Out {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void var(uint64_t v) { while (v >= 128) { b.push_back(uint8_t(v | 128)); v >>= 7; } b.push_back(uint8_t(v)); }
    void raw(const void* p, size_t n) {
        if (!n) return;
        const auto* q = static_cast<const uint8_t*>(p);
        b.insert(b.end(), q, q + n);
    }
};

struct In {
    const uint8_t* p;
    const uint8_t* e;
    uint8_t u8() { if (p >= e) throw std::runtime_error("pyr53: truncated stream"); return *p++; }
    uint64_t var() {
        uint64_t v = 0; int s = 0;
        for (;;) {
            if (s > 63) throw std::runtime_error("pyr53: bad varint");
            uint8_t c = u8(); v |= uint64_t(c & 127) << s;
            if (!(c & 128)) return v;
            s += 7;
        }
    }
    const uint8_t* take(size_t n) {
        if (size_t(e - p) < n) throw std::runtime_error("pyr53: truncated payload");
        const uint8_t* q = p; p += n; return q;
    }
};

// ---- Pyramid level geometry ----
struct Pyramid {
    int L = 0;
    std::vector<int> lw, lh;
};

static Pyramid make_levels(int W, int H) {
    Pyramid c;
    c.lw.push_back(W); c.lh.push_back(H);
    while (size_t(c.lw.back()) * size_t(c.lh.back()) > kMaxLLArea &&
           std::min(c.lw.back(), c.lh.back()) > 4 &&
           int(c.lw.size()) < 8) {
        c.lw.push_back((c.lw.back() + 1) >> 1);
        c.lh.push_back((c.lh.back() + 1) >> 1);
    }
    c.L = int(c.lw.size()) - 1;
    return c;
}

struct BandIP { int l, x0, w, h, r0, rs; };

static std::vector<BandIP> make_bands(const Pyramid& c) {
    std::vector<BandIP> bs;
    bs.push_back({c.L, 0, c.lw[c.L], c.lh[c.L], 0, 1 << c.L});
    for (int l = c.L - 1; l >= 0; --l) {
        const int w0 = (c.lw[l] + 1) >> 1, w1 = c.lw[l] >> 1;
        const int h0 = (c.lh[l] + 1) >> 1, h1 = c.lh[l] >> 1;
        const int s = 1 << l, s2 = s << 1;
        bs.push_back({l, w0, w1, h0, 0, s2}); // HL
        bs.push_back({l, 0,  w0, h1, s, s2}); // LH
        bs.push_back({l, w0, w1, h1, s, s2}); // HH
    }
    return bs;
}

static inline int16_t* brow(int16_t* P, int W, const BandIP& b, int y) {
    return P + size_t(b.r0 + y * b.rs) * size_t(W) + b.x0;
}
static inline const int16_t* brow(const int16_t* P, int W, const BandIP& b, int y) {
    return P + size_t(b.r0 + y * b.rs) * size_t(W) + b.x0;
}

// ---- L1d in-place 5/3 pyramid transform ----
static inline int find_l1_level(const Pyramid& c) {
    if (c.L <= 1 || size_t(c.lw[0]) * size_t(c.lh[0]) <= kL1Area) return c.L;
    for (int l = 1; l < c.L; ++l)
        if (size_t(c.lw[l]) * size_t(c.lh[l]) <= kL1Area) return l;
    return c.L;
}

static void fwd_pyramid_ip(int16_t* P, int W, const Pyramid& c, xf16::Work& wk, std::vector<int16_t>& l1) {
    const int lip = find_l1_level(c);
    for (int l = 0; l < lip; ++l) xf16::fwd2_ip(P, size_t(W) << l, c.lw[l], c.lh[l], wk);
    if (lip < c.L) {
        const int wp = c.lw[lip], hp = c.lh[lip];
        const size_t sw = size_t(wp) + ((wp & 63) == 0 ? 8u : 0u);
        if (l1.size() < sw * size_t(hp)) l1.resize(sw * size_t(hp));
        for (int y = 0; y < hp; ++y)
            memcpy(l1.data() + size_t(y) * sw, P + (size_t(y) << lip) * size_t(W), size_t(wp) * 2);
        for (int l = lip; l < c.L; ++l)
            xf16::fwd2_ip(l1.data(), sw << (l - lip), c.lw[l], c.lh[l], wk);
        for (int y = 0; y < hp; ++y)
            memcpy(P + (size_t(y) << lip) * size_t(W), l1.data() + size_t(y) * sw, size_t(wp) * 2);
    }
}

static void inv_pyramid_ip(int16_t* P, int W, const Pyramid& c, xf16::Work& wk, std::vector<int16_t>& l1) {
    const int lip = find_l1_level(c);
    if (lip < c.L) {
        const int wp = c.lw[lip], hp = c.lh[lip];
        const size_t sw = size_t(wp) + ((wp & 63) == 0 ? 8u : 0u);
        if (l1.size() < sw * size_t(hp)) l1.resize(sw * size_t(hp));
        for (int y = 0; y < hp; ++y)
            memcpy(l1.data() + size_t(y) * sw, P + (size_t(y) << lip) * size_t(W), size_t(wp) * 2);
        for (int l = c.L - 1; l >= lip; --l)
            xf16::inv2_ip(l1.data(), sw << (l - lip), c.lw[l], c.lh[l], wk);
        for (int y = 0; y < hp; ++y)
            memcpy(P + (size_t(y) << lip) * size_t(W), l1.data() + size_t(y) * sw, size_t(wp) * 2);
    }
    for (int l = lip - 1; l >= 0; --l) xf16::inv2_ip(P, size_t(W) << l, c.lw[l], c.lh[l], wk);
}

// ---- FSE4 decode table builders ----
struct CtxDec {
    BIT_DStream_t bd;
    uint32_t st[4] = {};
    const uint32_t* T[16] = {};
    size_t i = 0;
    std::vector<uint32_t> tab;
    unsigned tl = 0;
};

static bool build_dtable_common(const short* norm, unsigned mx, unsigned tl, uint32_t* T, bool do_unzz) {
    uint16_t nxt[1024];
    const uint32_t ts = 1u << tl, mask = ts - 1, step = (ts >> 1) + (ts >> 3) + 3;
    uint32_t hi = ts - 1;
    for (unsigned s = 0; s <= mx; ++s) {
        if (norm[s] == -1) { T[hi--] = s; nxt[s] = 1; }
        else nxt[s] = uint16_t(norm[s]);
    }
    uint32_t pos = 0;
    for (unsigned s = 0; s <= mx; ++s) {
        for (int k = 0; k < norm[s]; ++k) {
            T[pos] = s;
            pos = (pos + step) & mask;
            while (pos > hi) pos = (pos + step) & mask;
        }
    }
    if (pos) return false;
    for (uint32_t u = 0; u < ts; ++u) {
        uint32_t s = T[u], ns = nxt[s]++, nb = tl - bwv(ns) + 1;
        uint32_t val = do_unzz ? (uint32_t(int32_t(unzz16(uint16_t(s)))) << 20) : (s << 20);
        T[u] = (((ns << nb) - ts) & 0xffffu) | (nb << 16) | val;
    }
    return true;
}

static void dec_ctxsw_init(In& in, CtxDec& d, int nc, bool do_unzz) {
    if (in.u8() != 8) throw std::runtime_error("pyr53: bad fse4 mode");
    const size_t len = size_t(in.var());
    const uint8_t* src = in.take(len);
    size_t h = 0;
    if (len < 3) throw std::runtime_error("pyr53: short fse4 header");
    const unsigned tl = src[h++];
    const unsigned present = unsigned(src[h]) | (unsigned(src[h + 1]) << 8);
    h += 2;
    if (tl < 5 || tl > 13) throw std::runtime_error("pyr53: bad tableLog");
    d.tab.resize(size_t(nc) << tl);
    d.tl = tl;
    for (int k = 0; k < nc; ++k) {
        d.T[k] = nullptr;
        if (!(present >> k & 1)) continue;
        short norm[1024];
        unsigned mx = 1023, tk = 0;
        size_t hh = FSE_readNCount(norm, &mx, &tk, src + h, len - h);
        if (FSE_isError(hh) || tk != tl) throw std::runtime_error("pyr53: bad NCount");
        h += hh;
        uint32_t* T = &d.tab[size_t(k) << tl];
        if (!build_dtable_common(norm, mx, tl, T, do_unzz)) throw std::runtime_error("pyr53: bad spread");
        d.T[k] = T;
    }
    if (FSE_isError(BIT_initDStream(&d.bd, src + h, len - h))) throw std::runtime_error("pyr53: bad bitstream");
    for (int k = 0; k < 4; ++k) {
        d.st[k] = uint32_t(BIT_readBits(&d.bd, tl));
        BIT_reloadDStream(&d.bd);
    }
    d.i = 0;
}

// ---- LL thumbnail coder: 5/3(<=4) + integer Haar(->1x1) + 2B DC + e25 1-class FSE4 (TL<=8) ----
static constexpr int kNE = 25;
struct E25Table {
    uint16_t base[kNE];
    uint8_t  bits[kNE];
    uint8_t  lut[2048];
    E25Table() {
        for (int i = 0; i <= 4; ++i) { base[i] = uint16_t(i); bits[i] = 0; }
        uint32_t b = 5;
        for (int c = 5; c < kNE; ++c) {
            int nb = (c == kNE - 1) ? 16 : (c - 3) / 2;
            base[c] = uint16_t(b); bits[c] = uint8_t(nb); b += (1u << nb);
        }
        for (int v = 0; v < 2048; ++v) {
            int c = 0; while (c + 1 < kNE && v >= base[c + 1]) ++c;
            lut[v] = uint8_t(c);
        }
    }
    inline int get_e(uint32_t z) const {
        if (z < 2048u) return lut[z];
        int c = 17; while (c + 1 < kNE && z >= base[c + 1]) ++c;
        return c;
    }
};
static const E25Table kE25;

struct BitW {
    uint8_t* p = nullptr;
    size_t len = 0;
    uint64_t acc = 0;
    int cnt = 0;
    inline void put(uint32_t val, int nbits) {
        if (!nbits) return;
        acc |= uint64_t(val) << cnt; cnt += nbits;
        while (cnt >= 8) { p[len++] = uint8_t(acc); acc >>= 8; cnt -= 8; }
    }
    inline void flush() { if (cnt > 0) { p[len++] = uint8_t(acc); acc = 0; cnt = 0; } }
};

struct BitR {
    const uint8_t* p = nullptr;
    const uint8_t* e = nullptr;
    uint64_t acc = 0;
    int cnt = 0;
    inline uint32_t get(int nbits) {
        if (!nbits) return 0;
        while (cnt < nbits) {
            uint8_t byte = (p < e) ? *p++ : 0;
            acc |= uint64_t(byte) << cnt; cnt += 8;
        }
        uint32_t v = uint32_t(acc & ((1u << nbits) - 1u));
        acc >>= nbits; cnt -= nbits;
        return v;
    }
};

struct HaarScratch {
    std::vector<int16_t> cur, next, tmpL, tmpH, col, clo, chi;
    struct Step { int w, h; size_t off; };
    std::vector<Step> steps;
};

static inline void haar_fwd_1d(const int16_t* in, int n, int16_t* lo, int16_t* hi) {
    const int nh = n >> 1;
    for (int i = 0; i < nh; ++i) { int a = in[2 * i], b = in[2 * i + 1], d = b - a; lo[i] = int16_t(a + (d >> 1)); hi[i] = int16_t(d); }
    if (n & 1) lo[nh] = in[n - 1];
}
static inline void haar_inv_1d(const int16_t* lo, const int16_t* hi, int n, int16_t* out) {
    const int nh = n >> 1;
    for (int i = 0; i < nh; ++i) { int d = hi[i], a = lo[i] - (d >> 1); out[2 * i] = int16_t(a); out[2 * i + 1] = int16_t(a + d); }
    if (n & 1) out[n - 1] = lo[nh];
}

static int16_t haar_2d_fwd(HaarScratch& hs, int w, int h, std::vector<uint16_t>& det) {
    det.clear();
    while (w > 1 || h > 1) {
        const int lw = (w + 1) >> 1, hw = w >> 1, lh = (h + 1) >> 1, hh = h >> 1;
        hs.tmpL.resize(size_t(h) * lw); hs.tmpH.resize(size_t(h) * hw);
        if (w > 1) {
            for (int y = 0; y < h; ++y) haar_fwd_1d(&hs.cur[size_t(y) * w], w, &hs.tmpL[size_t(y) * lw], &hs.tmpH[size_t(y) * hw]);
        } else memcpy(hs.tmpL.data(), hs.cur.data(), size_t(h) * lw * 2);
        hs.next.resize(size_t(lh) * lw);
        if (h > 1) {
            hs.col.resize(h); hs.clo.resize(lh); hs.chi.resize(hh);
            for (int x = 0; x < lw; ++x) {
                for (int y = 0; y < h; ++y) hs.col[y] = hs.tmpL[size_t(y) * lw + x];
                haar_fwd_1d(hs.col.data(), h, hs.clo.data(), hs.chi.data());
                for (int y = 0; y < lh; ++y) hs.next[size_t(y) * lw + x] = hs.clo[y];
                for (int y = 0; y < hh; ++y) det.push_back(zz16(hs.chi[y]));
            }
            for (int x = 0; x < hw; ++x) {
                for (int y = 0; y < h; ++y) hs.col[y] = hs.tmpH[size_t(y) * hw + x];
                haar_fwd_1d(hs.col.data(), h, hs.clo.data(), hs.chi.data());
                for (int y = 0; y < lh; ++y) det.push_back(zz16(hs.clo[y]));
                for (int y = 0; y < hh; ++y) det.push_back(zz16(hs.chi[y]));
            }
        } else {
            memcpy(hs.next.data(), hs.tmpL.data(), size_t(lh) * lw * 2);
            for (int x = 0; x < hw; ++x) det.push_back(zz16(hs.tmpH[x]));
        }
        hs.cur.swap(hs.next); w = lw; h = lh;
    }
    return hs.cur[0];
}

static void haar_2d_inv(HaarScratch& hs, int16_t dc, const int16_t* det, int W, int H) {
    hs.steps.clear();
    int w = W, h = H; size_t off = 0;
    while (w > 1 || h > 1) {
        const int lw = (w + 1) >> 1, hw = w >> 1, lh = (h + 1) >> 1, hh = h >> 1;
        hs.steps.push_back({w, h, off});
        off += (h > 1) ? (size_t(lw) * hh + size_t(hw) * (lh + hh)) : size_t(hw);
        w = lw; h = lh;
    }
    hs.cur.resize(1); hs.cur[0] = dc;
    for (int s = int(hs.steps.size()) - 1; s >= 0; --s) {
        w = hs.steps[s].w; h = hs.steps[s].h;
        const int lw = (w + 1) >> 1, hw = w >> 1, lh = (h + 1) >> 1, hh = h >> 1;
        size_t p = hs.steps[s].off;
        hs.tmpL.resize(size_t(h) * lw); hs.tmpH.resize(size_t(h) * hw);
        if (h > 1) {
            hs.col.resize(h); hs.clo.resize(lh); hs.chi.resize(hh);
            for (int x = 0; x < lw; ++x) {
                for (int y = 0; y < lh; ++y) hs.clo[y] = hs.cur[size_t(y) * lw + x];
                for (int y = 0; y < hh; ++y) hs.chi[y] = det[p++];
                haar_inv_1d(hs.clo.data(), hs.chi.data(), h, hs.col.data());
                for (int y = 0; y < h; ++y) hs.tmpL[size_t(y) * lw + x] = hs.col[y];
            }
            for (int x = 0; x < hw; ++x) {
                for (int y = 0; y < lh; ++y) hs.clo[y] = det[p++];
                for (int y = 0; y < hh; ++y) hs.chi[y] = det[p++];
                haar_inv_1d(hs.clo.data(), hs.chi.data(), h, hs.col.data());
                for (int y = 0; y < h; ++y) hs.tmpH[size_t(y) * hw + x] = hs.col[y];
            }
        } else {
            memcpy(hs.tmpL.data(), hs.cur.data(), size_t(h) * lw * 2);
            for (int x = 0; x < hw; ++x) hs.tmpH[x] = det[p++];
        }
        hs.next.resize(size_t(h) * w);
        if (w > 1) {
            for (int y = 0; y < h; ++y) haar_inv_1d(&hs.tmpL[size_t(y) * lw], &hs.tmpH[size_t(y) * hw], w, &hs.next[size_t(y) * w]);
        } else memcpy(hs.next.data(), hs.tmpL.data(), size_t(h) * w * 2);
        hs.cur.swap(hs.next);
    }
}

struct LLBand { int w, h, x0, r0, rs; };
static void build_ll_bands(int bw, int bh, int& L4, int lw[8], int lh[8], int& cw, int& ch, std::vector<LLBand>& bs) {
    L4 = 0; cw = bw; ch = bh;
    while (std::min(cw, ch) > 4 && L4 < 8) { lw[L4] = cw; lh[L4] = ch; cw = (cw + 1) >> 1; ch = (ch + 1) >> 1; ++L4; }
    bs.clear();
    for (int l = L4 - 1; l >= 0; --l) {
        const int w0 = (lw[l] + 1) >> 1, w1 = lw[l] >> 1, h0 = (lh[l] + 1) >> 1, h1 = lh[l] >> 1;
        const int s = 1 << l, s2 = s << 1;
        bs.push_back({w1, h0, w0, 0, s2}); // HL
        bs.push_back({w0, h1, 0,  s, s2}); // LH
        bs.push_back({w1, h1, w0, s, s2}); // HH
    }
}

static void enc_e25_1cls(Out& o, const uint16_t* s, size_t n, std::vector<uint8_t>& tmp) {
    unsigned cnt[32] = {0}, mx = 0;
    for (size_t i = 0; i < n; ++i) cnt[s[i]]++;
    int dist = 0;
    for (unsigned v = 0; v < kNE; ++v) if (cnt[v]) { mx = v; dist++; }
    unsigned nk = unsigned(n);
    if (dist == 1) { unsigned v = mx ? 0 : 1; cnt[v] = 1; nk++; mx = std::max(mx, v); }
    const unsigned tcap = std::min(kLLMaxTL, std::max(6u, bwv(uint32_t(n)) > 4 ? bwv(uint32_t(n)) - 4 : 6u));
    const unsigned tl = std::max(5u, FSE_optimalTableLog(tcap, nk, mx));
    const size_t cap = n * 2 + 1024;
    if (tmp.size() < cap) tmp.resize(cap);
    uint8_t* dst = tmp.data(); size_t h = 0;
    dst[h++] = uint8_t(tl); dst[h++] = 1; dst[h++] = 0; // present mask = bit 0
    short norm[32];
    if (FSE_isError(FSE_normalizeCount(norm, tl, cnt, nk, mx))) throw std::runtime_error("pyr53: ll norm");
    size_t hh = FSE_writeNCount(dst + h, cap - h, norm, mx, tl);
    if (FSE_isError(hh)) throw std::runtime_error("pyr53: ll ncount");
    h += hh;
    FSE_CTable ct[FSE_CTABLE_SIZE_U32(9, 31)];
    if (FSE_isError(FSE_buildCTableU16(ct, norm, mx, tl))) throw std::runtime_error("pyr53: ll ctable");
    BIT_CStream_t bc;
    if (FSE_isError(BIT_initCStream(&bc, dst + h, cap - h))) throw std::runtime_error("pyr53: ll bs");
    const size_t L = std::min<size_t>(n, 4);
    FSE_CState_t st[4]; size_t i = n;
    for (size_t j = 0; j < L; ++j) { --i; FSE_initCState2(&st[i & 3], ct, s[i]); }
    while (i > 0 && (i & 3)) { --i; FSE_encodeSymbol(&bc, &st[i & 3], s[i]); if ((i & 3) == 0) BIT_flushBits(&bc); }
    for (; i >= 4; i -= 4) {
        FSE_encodeSymbol(&bc, &st[(i - 1) & 3], s[i - 1]);
        FSE_encodeSymbol(&bc, &st[(i - 2) & 3], s[i - 2]);
        FSE_encodeSymbol(&bc, &st[(i - 3) & 3], s[i - 3]);
        FSE_encodeSymbol(&bc, &st[(i - 4) & 3], s[i - 4]);
        BIT_flushBits(&bc);
    }
    for (size_t k = L; k-- > 0;) FSE_flushCState(&bc, &st[k]);
    size_t cs = BIT_closeCStream(&bc);
    if (!cs) throw std::runtime_error("pyr53: ll ovf");
    o.u8(8); o.var(h + cs); o.raw(dst, h + cs);
}

static inline void dec_e25_row_1cls(CtxDec& d, BitR& mr, int w, int16_t* r) {
    const size_t i0 = d.i;
    uint32_t L0 = d.st[i0 & 3], L1 = d.st[(i0 + 1) & 3], L2 = d.st[(i0 + 2) & 3], L3 = d.st[(i0 + 3) & 3];
    BIT_DStream_t bd = d.bd;
    const uint32_t* const T0 = d.T[0];
    int x = 0;
#define DECE1(Lk, idx) { \
    const uint32_t entry = T0[Lk]; \
    const uint32_t sym = entry >> 20; \
    Lk = (entry & 0xffffu) + uint32_t(BIT_readBits(&bd, (entry >> 16) & 15)); \
    r[idx] = unzz16(uint16_t(kE25.base[sym] + mr.get(kE25.bits[sym]))); \
}
    for (; x + 4 <= w; x += 4) { BIT_reloadDStream(&bd); DECE1(L0, x) DECE1(L1, x + 1) DECE1(L2, x + 2) DECE1(L3, x + 3) }
    const int t = w - x;
    if (t) { BIT_reloadDStream(&bd); DECE1(L0, x) if (t > 1) DECE1(L1, x + 1) if (t > 2) DECE1(L2, x + 2) }
#undef DECE1
    d.st[i0 & 3] = L0; d.st[(i0 + 1) & 3] = L1; d.st[(i0 + 2) & 3] = L2; d.st[(i0 + 3) & 3] = L3;
    d.bd = bd; d.i = i0 + size_t(w);
}

struct LLWork {
    std::vector<int16_t> buf, hdet_i;
    std::vector<uint16_t> hdet_u, e25;
    std::vector<uint8_t> mbytes;
    std::vector<LLBand> bs;
    xf16::Work wk;
    HaarScratch hs;
    CtxDec dec;
};

static void enc_ll(Out& o, const int16_t* P, int W, const BandIP& b, LLWork& st, std::vector<uint8_t>& tmp) {
    const int bw = b.w, bh = b.h;
    const size_t sw = size_t(bw) + ((bw & 63) == 0 ? 8u : 0u);
    if (st.buf.size() < sw * size_t(bh)) st.buf.resize(sw * size_t(bh));
    for (int y = 0; y < bh; ++y) memcpy(st.buf.data() + size_t(y) * sw, brow(P, W, b, y), size_t(bw) * 2);
    if (bw == 1 && bh == 1) { o.raw(st.buf.data(), 2); return; }

    int L4, lw[8], lh[8], cw, ch;
    build_ll_bands(bw, bh, L4, lw, lh, cw, ch, st.bs);
    for (int l = 0; l < L4; ++l) xf16::fwd2_ip(st.buf.data(), sw << l, lw[l], lh[l], st.wk);

    st.hs.cur.resize(size_t(cw) * ch);
    for (int y = 0; y < ch; ++y) memcpy(&st.hs.cur[size_t(y) * cw], st.buf.data() + (size_t(y) << L4) * sw, size_t(cw) * 2);
    int16_t dc = haar_2d_fwd(st.hs, cw, ch, st.hdet_u);
    o.raw(&dc, 2);

    const size_t n = size_t(bw) * bh - 1;
    st.e25.resize(n);
    if (st.mbytes.size() < n * 2 + 16) st.mbytes.resize(n * 2 + 16);
    BitW mw{st.mbytes.data(), 0, 0, 0};
    size_t pos = 0;
    for (uint16_t z : st.hdet_u) {
        int e = kE25.get_e(z); st.e25[pos++] = uint16_t(e);
        mw.put(z - kE25.base[e], kE25.bits[e]);
    }
    for (const LLBand& sb : st.bs) {
        for (int y = 0; y < sb.h; ++y) {
            const int16_t* row = st.buf.data() + size_t(sb.r0 + y * sb.rs) * sw + sb.x0;
            for (int x = 0; x < sb.w; ++x) {
                uint16_t z = zz16(row[x]);
                int e = kE25.get_e(z); st.e25[pos++] = uint16_t(e);
                mw.put(z - kE25.base[e], kE25.bits[e]);
            }
        }
    }
    mw.flush();
    if (n < 16) {
        o.u8(0);
        for (size_t i = 0; i < n; ++i) o.u8(uint8_t(st.e25[i]));
    } else {
        enc_e25_1cls(o, st.e25.data(), n, tmp);
    }
    o.var(mw.len);
    if (mw.len) o.raw(st.mbytes.data(), mw.len);
}

static void dec_ll(In& in, int16_t* P, int W, const BandIP& b, LLWork& st) {
    const int bw = b.w, bh = b.h;
    const size_t sw = size_t(bw) + ((bw & 63) == 0 ? 8u : 0u);
    if (st.buf.size() < sw * size_t(bh)) st.buf.resize(sw * size_t(bh));
    int16_t dc; memcpy(&dc, in.take(2), 2);
    if (bw == 1 && bh == 1) { brow(P, W, b, 0)[0] = dc; return; }

    int L4, lw[8], lh[8], cw, ch;
    build_ll_bands(bw, bh, L4, lw, lh, cw, ch, st.bs);
    const size_t n = size_t(bw) * bh - 1;
    const uint8_t* raw_e = nullptr; size_t raw_pos = 0;
    if (n < 16) {
        if (in.u8() != 0) throw std::runtime_error("pyr53: ll raw");
        raw_e = in.take(n);
    } else {
        dec_ctxsw_init(in, st.dec, 1, false);
    }
    const size_t mlen = size_t(in.var());
    const uint8_t* mp = mlen ? in.take(mlen) : nullptr;
    BitR mr{mp, mp + mlen, 0, 0};

    const size_t nh = size_t(cw) * ch - 1;
    st.hdet_i.resize(nh);
    if (nh > 0) {
        if (raw_e) {
            for (size_t i = 0; i < nh; ++i) {
                uint8_t sym = raw_e[raw_pos++];
                st.hdet_i[i] = unzz16(uint16_t(kE25.base[sym] + mr.get(kE25.bits[sym])));
            }
        } else {
            dec_e25_row_1cls(st.dec, mr, int(nh), st.hdet_i.data());
        }
    }
    haar_2d_inv(st.hs, dc, st.hdet_i.data(), cw, ch);
    for (int y = 0; y < ch; ++y)
        memcpy(st.buf.data() + (size_t(y) << L4) * sw, &st.hs.cur[size_t(y) * cw], size_t(cw) * 2);

    for (const LLBand& sb : st.bs) {
        for (int y = 0; y < sb.h; ++y) {
            int16_t* row = st.buf.data() + size_t(sb.r0 + y * sb.rs) * sw + sb.x0;
            if (raw_e) {
                for (int x = 0; x < sb.w; ++x) {
                    uint8_t sym = raw_e[raw_pos++];
                    row[x] = unzz16(uint16_t(kE25.base[sym] + mr.get(kE25.bits[sym])));
                }
            } else {
                dec_e25_row_1cls(st.dec, mr, sb.w, row);
            }
        }
    }
    for (int l = L4 - 1; l >= 0; --l) xf16::inv2_ip(st.buf.data(), sw << l, lw[l], lh[l], st.wk);
    for (int y = 0; y < bh; ++y) memcpy(brow(P, W, b, y), st.buf.data() + size_t(y) * sw, size_t(bw) * 2);
}

// ---- Detail subband coder: QUADCTX=1 (3x3-smoothed parent map -> 2x2 quad classes -> 4-lane FSE4 TL<=10) ----
struct ParCache {
    int W = 0, H = 0, pi = -1;
    size_t pg = 0;
    int pw = 0, ph = 0;
    int16_t* m[3] = {};
    int16_t* tmp[3] = {};

    void reset() { pi = -1; }
    void ensure(const int16_t* P, int W_, int H_, int pi_, const std::vector<BandIP>& bs, size_t pg_) {
        if (W == W_ && H == H_ && pi == pi_ && pg == pg_) return;
        W = W_; H = H_; pi = pi_; pg = pg_;
        const BandIP& b0 = bs[pg], &b1 = bs[pg + 1], &b2 = bs[pg + 2];
        pw = std::max({b0.w, b1.w, b2.w});
        ph = std::max({b0.h, b1.h, b2.h});
        const size_t sz = size_t(ph) * pw;
        const int minw = std::min({b0.w, b1.w, b2.w});
        for (int y = 0; y < ph; ++y) {
            const int16_t* r0 = brow(P, W, b0, std::min(y, b0.h - 1));
            const int16_t* r1 = brow(P, W, b1, std::min(y, b1.h - 1));
            const int16_t* r2 = brow(P, W, b2, std::min(y, b2.h - 1));
            int16_t* d0 = m[0] + size_t(y) * pw;
            int16_t* d1 = m[1] + size_t(y) * pw;
            int16_t* d2 = m[2] + size_t(y) * pw;
            int x = 0;
#ifdef PYR53_HAS_AVX2
            const __m256i cap = _mm256_set1_epi16(2047), k2 = _mm256_set1_epi16(2);
            for (; x + 16 <= minw; x += 16) {
                const __m256i a0 = _mm256_min_epi16(_mm256_abs_epi16(_mm256_loadu_si256((const __m256i*)(r0 + x))), cap);
                const __m256i a1 = _mm256_min_epi16(_mm256_abs_epi16(_mm256_loadu_si256((const __m256i*)(r1 + x))), cap);
                const __m256i a2 = _mm256_min_epi16(_mm256_abs_epi16(_mm256_loadu_si256((const __m256i*)(r2 + x))), cap);
                const __m256i s = _mm256_add_epi16(_mm256_add_epi16(a0, a1), _mm256_add_epi16(a2, k2));
                _mm256_storeu_si256((__m256i*)(d0 + x), _mm256_srli_epi16(_mm256_add_epi16(s, a0), 2));
                _mm256_storeu_si256((__m256i*)(d1 + x), _mm256_srli_epi16(_mm256_add_epi16(s, a1), 2));
                _mm256_storeu_si256((__m256i*)(d2 + x), _mm256_srli_epi16(_mm256_add_epi16(s, a2), 2));
            }
#endif
            for (; x < pw; ++x) {
                const int a0 = std::min(iabs16(r0[std::min(x, b0.w - 1)]), 2047);
                const int a1 = std::min(iabs16(r1[std::min(x, b1.w - 1)]), 2047);
                const int a2 = std::min(iabs16(r2[std::min(x, b2.w - 1)]), 2047);
                const int s = a0 + a1 + a2 + 2;
                d0[x] = int16_t((s + a0) >> 2);
                d1[x] = int16_t((s + a1) >> 2);
                d2[x] = int16_t((s + a2) >> 2);
            }
        }
        // 3x3 cross smoothing on parent maps
        for (int k = 0; k < 3; ++k) {
            
            for (int y = 0; y < ph; ++y) {
                const int16_t* u = m[k] + size_t(std::max(0, y - 1)) * pw;
                const int16_t* c = m[k] + size_t(y) * pw;
                const int16_t* d = m[k] + size_t(std::min(ph - 1, y + 1)) * pw;
                int16_t* o = tmp[k] + size_t(y) * pw;
                o[0] = int16_t((5 * c[0] + u[0] + d[0] + c[pw > 1 ? 1 : 0] + 4) >> 3);
                int x = 1;
#ifdef PYR53_HAS_AVX2
                const __m256i k4 = _mm256_set1_epi16(4);
                for (; x + 16 < pw; x += 16) {
                    const __m256i vc = _mm256_loadu_si256((const __m256i*)(c + x));
                    const __m256i vl = _mm256_loadu_si256((const __m256i*)(c + x - 1));
                    const __m256i vr = _mm256_loadu_si256((const __m256i*)(c + x + 1));
                    const __m256i vu = _mm256_loadu_si256((const __m256i*)(u + x));
                    const __m256i vd = _mm256_loadu_si256((const __m256i*)(d + x));
                    __m256i s = _mm256_add_epi16(_mm256_slli_epi16(vc, 2),
                                _mm256_add_epi16(_mm256_add_epi16(vl, vr), _mm256_add_epi16(vu, vd)));
                    _mm256_storeu_si256((__m256i*)(o + x), _mm256_srli_epi16(_mm256_add_epi16(s, k4), 3));
                }
#endif
                for (; x < pw; ++x)
                    o[x] = int16_t((4 * c[x] + u[x] + d[x] + c[x - 1] + c[std::min(pw - 1, x + 1)] + 4) >> 3);
            }
            std::swap(m[k], tmp[k]);
        }
    }
};

#ifdef PYR53_HAS_AVX2
static inline __m128i act16_to_cls_avx2(__m256i a, int nt) {
    const __m256i lo32 = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(a));
    const __m256i hi32 = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(a, 1));
    const __m256i k254 = _mm256_set1_epi32(254), k1 = _mm256_set1_epi32(1), knt = _mm256_set1_epi32(nt);
    const __m256i flo = _mm256_sub_epi32(_mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(lo32)), 22), k254);
    const __m256i fhi = _mm256_sub_epi32(_mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(hi32)), 22), k254);
    const __m256i clo = _mm256_min_epi32(_mm256_max_epi32(_mm256_min_epi32(lo32, k1), flo), knt);
    const __m256i chi = _mm256_min_epi32(_mm256_max_epi32(_mm256_min_epi32(hi32, k1), fhi), knt);
    const __m256i p16 = _mm256_permute4x64_epi64(_mm256_packus_epi32(clo, chi), 0xD8);
    const __m256i p8  = _mm256_permute4x64_epi64(_mm256_packus_epi16(p16, p16), 0x08);
    return _mm256_castsi256_si128(p8);
}
#endif

static inline uint8_t act1_to_cls(int a, int nt) {
    if (a <= 1) return uint8_t(a > 0 ? std::min(1, nt) : 0);
    const int b = 32 - __builtin_clz(uint32_t(a));
    const int c = (b == 2) ? a : (2 * b - 2 + ((a >> (b - 2)) & 1));
    return uint8_t(std::min(c, nt));
}

static inline int detail_nc(size_t n) { return n < 4096 ? 4 : (n < 16384 ? 6 : kMaxCtx); }

static void fill_par_kc(ParCache& pc, const int16_t* P, int W, int H, int pi,
                        const std::vector<BandIP>& bs, size_t bi, int nc,
                        uint8_t* kcp, int& pw_out, int& ph_out) {
    const int ori = int((bi - 1) % 3);
    const size_t grp = bi - size_t(ori);
    const int nt = nc - 1;
    if (grp < 4) {
        pw_out = (bs[bi].w + 1) >> 1; ph_out = (bs[bi].h + 1) >> 1;
        memset(kcp, 0, size_t(pw_out) * ph_out + 32);
        return;
    }
    pc.ensure(P, W, H, pi, bs, grp - 3);
    pw_out = pc.pw; ph_out = pc.ph;
    const size_t n = size_t(pw_out) * ph_out;
    const int16_t* src = pc.m[ori];
    size_t i = 0;
#ifdef PYR53_HAS_AVX2
    for (; i + 16 <= n; i += 16)
        _mm_storeu_si128((__m128i*)(kcp + i), act16_to_cls_avx2(_mm256_loadu_si256((const __m256i*)(src + i)), nt));
#endif
    for (; i < n; ++i) kcp[i] = act1_to_cls(src[i], nt);
}

struct DetailWork {
    ParCache pc;
    uint16_t* z = nullptr;
    uint8_t* kc = nullptr;
    uint8_t* kcp = nullptr;
    uint8_t* qcls = nullptr;
    std::vector<uint32_t> ex;
    std::vector<unsigned> cnt;
    std::vector<FSE_CTable> ct;
    CtxDec dec;
    DetailWork() : ct(16 * FSE_CTABLE_SIZE_U32(13, 1023)) {}
};

static void enc_detail(Out& o, const int16_t* P, int pi, int W, int H,
                       const std::vector<BandIP>& bs, size_t bi, DetailWork& dw, std::vector<uint8_t>& t, bool strong) {
    const BandIP& b = bs[bi];
    const int w = b.w, h = b.h;
    const size_t n = size_t(w) * h;
    const int nc = detail_nc(n);
    if (n < 4) {
        size_t k = 0;
        for (int y = 0; y < h; ++y) { const int16_t* r = brow(P, W, b, y); for (int x = 0; x < w; ++x) dw.z[k++] = zz16(r[x]); }
        o.u8(0); o.raw(dw.z, n * 2); return;
    }
    int pw = 0, ph = 0;
    fill_par_kc(dw.pc, P, W, H, pi, bs, bi, nc, dw.kcp, pw, ph);
    dw.ex.clear();
    dw.cnt.assign(size_t(nc) * 1024, 0);
    unsigned nk[16] = {0}, mx[16] = {0};
    const bool even_w = (w & 1) == 0;
    const size_t nq_even = even_w ? (size_t(w >> 1) * size_t(h >> 1)) : 0;
    (void)nq_even;

    size_t k = 0, qi = 0;
    uint16_t* __restrict zp = dw.z;
    unsigned* __restrict cntp = dw.cnt.data();
    int y = 0;
    const int lim_x_base = std::min(w & ~1, pw * 2);
    for (; y + 2 <= h; y += 2) {
        const int16_t* r0 = brow(P, W, b, y);
        const int16_t* r1 = brow(P, W, b, y + 1);
        const uint8_t* kr = dw.kcp + size_t(std::min(y >> 1, ph - 1)) * pw;
        int x = 0;
#ifdef PYR53_HAS_AVX2
        const __m256i v_cap = _mm256_set1_epi16(1022);
        const int lim_v = lim_x_base & ~15;
        for (; x < lim_v; x += 16) {
            const __m256i a0 = _mm256_loadu_si256((const __m256i*)(r0 + x));
            const __m256i a1 = _mm256_loadu_si256((const __m256i*)(r1 + x));
            const __m256i z0 = _mm256_xor_si256(_mm256_slli_epi16(a0, 1), _mm256_srai_epi16(a0, 15));
            const __m256i z1 = _mm256_xor_si256(_mm256_slli_epi16(a1, 1), _mm256_srai_epi16(a1, 15));
            const __m256i lo = _mm256_unpacklo_epi32(z0, z1);
            const __m256i hi = _mm256_unpackhi_epi32(z0, z1);
            _mm256_storeu_si256((__m256i*)(zp + k),      _mm256_permute2x128_si256(lo, hi, 0x20));
            _mm256_storeu_si256((__m256i*)(zp + k + 16), _mm256_permute2x128_si256(lo, hi, 0x31));
            const __m256i mxv = _mm256_max_epu16(z0, z1);
            if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpeq_epi16(_mm256_max_epu16(mxv, v_cap), v_cap)) != -1, 0)) {
                for (int j = 0; j < 32; ++j)
                    if (zp[k + j] >= 1023) { dw.ex.push_back(zp[k + j] - 1023u); zp[k + j] = 1023; }
            }
            const uint8_t* kp = kr + (x >> 1);
            if (even_w) { memcpy(dw.qcls + qi, kp, 8); qi += 8; }
            else {
                uint8_t* kd = dw.kc + k;
                for (int j = 0; j < 8; ++j) { uint8_t c = kp[j]; kd[j*4]=c; kd[j*4+1]=c; kd[j*4+2]=c; kd[j*4+3]=c; }
            }
            for (int j = 0; j < 8; ++j) {
                const uint8_t c = kp[j];
                unsigned* ck = cntp + size_t(c) * 1024;
                const uint16_t* q = zp + k + j * 4;
                ck[q[0]]++; ck[q[1]]++; ck[q[2]]++; ck[q[3]]++;
                nk[c] += 4;
            }
            k += 32;
        }
#endif
        for (; x + 2 <= w; x += 2) {
            const uint8_t c = kr[std::min(x >> 1, pw - 1)];
            uint16_t s0 = zz16(r0[x]), s1 = zz16(r0[x + 1]), s2 = zz16(r1[x]), s3 = zz16(r1[x + 1]);
            if (__builtin_expect((s0 | s1 | s2 | s3) >= 1023, 0)) {
                if (s0 >= 1023) { dw.ex.push_back(s0 - 1023u); s0 = 1023; }
                if (s1 >= 1023) { dw.ex.push_back(s1 - 1023u); s1 = 1023; }
                if (s2 >= 1023) { dw.ex.push_back(s2 - 1023u); s2 = 1023; }
                if (s3 >= 1023) { dw.ex.push_back(s3 - 1023u); s3 = 1023; }
            }
            zp[k] = s0; zp[k + 1] = s1; zp[k + 2] = s2; zp[k + 3] = s3;
            if (even_w) dw.qcls[qi++] = c;
            else { dw.kc[k] = c; dw.kc[k + 1] = c; dw.kc[k + 2] = c; dw.kc[k + 3] = c; }
            unsigned* ck = cntp + size_t(c) * 1024;
            ck[s0]++; ck[s1]++; ck[s2]++; ck[s3]++;
            nk[c] += 4; k += 4;
        }
        if (x < w) {
            const uint8_t c = kr[std::min(x >> 1, pw - 1)];
            uint16_t s0 = zz16(r0[x]), s1 = zz16(r1[x]);
            if (s0 >= 1023) { dw.ex.push_back(s0 - 1023u); s0 = 1023; }
            if (s1 >= 1023) { dw.ex.push_back(s1 - 1023u); s1 = 1023; }
            zp[k] = s0; dw.kc[k] = c; ++k;
            zp[k] = s1; dw.kc[k] = c; ++k;
            unsigned* ck = cntp + size_t(c) * 1024;
            ck[s0]++; ck[s1]++; nk[c] += 2;
        }
    }
    const size_t quad_end = k;
    if (y < h) {
        const int16_t* r0 = brow(P, W, b, y);
        const uint8_t* kr = dw.kcp + size_t(std::min(y >> 1, ph - 1)) * pw;
        
        for (int x = 0; x < w; ++x) {
            const uint8_t c = kr[std::min(x >> 1, pw - 1)];
            uint16_t s0 = zz16(r0[x]);
            if (s0 >= 1023) { dw.ex.push_back(s0 - 1023u); s0 = 1023; }
            zp[k] = s0; dw.kc[k] = c; ++k;
            cntp[size_t(c) * 1024 + s0]++; nk[c]++;
        }
    }

    o.var(dw.ex.size());
    for (uint32_t e : dw.ex) o.var(e);

    unsigned present = 0, tl = 5;
    const unsigned max_tl = strong ? 12u : kDetailMaxTL;
    const unsigned tcap = std::min(max_tl, std::max(9u, bwv(uint32_t(n)) > 5 ? bwv(uint32_t(n)) - 5 : 9u));
    for (int c = 0; c < nc; ++c) {
        if (!nk[c]) continue;
        present |= 1u << c;
        unsigned* ck = cntp + size_t(c) * 1024;
        int dist = 0;
        for (unsigned v = 0; v < 1024; ++v) if (ck[v]) { mx[c] = v; dist++; }
        if (dist == 1) { unsigned v = mx[c] ? 0 : 1; ck[v] = 1; nk[c]++; mx[c] = std::max(mx[c], v); }
        tl = std::max(tl, FSE_optimalTableLog(tcap, nk[c], mx[c]));
    }
    const size_t cap = n * 2 + 1024 + size_t(nc) * 600;
    if (t.size() < cap) t.resize(cap);
    size_t hd = 0; uint8_t* dst = t.data();
    dst[hd++] = uint8_t(tl); dst[hd++] = uint8_t(present); dst[hd++] = uint8_t(present >> 8);
    const size_t cts = FSE_CTABLE_SIZE_U32(13, 1023);
    const U16* stT[16];
    const FSE_symbolCompressionTransform* sTT[16];
    for (int c = 0; c < nc; ++c) {
        if (!(present >> c & 1)) continue;
        short norm[1024];
        if (FSE_isError(FSE_normalizeCount(norm, tl, cntp + size_t(c) * 1024, nk[c], mx[c]))) throw std::runtime_error("pyr53: norm");
        size_t hh = FSE_writeNCount(dst + hd, cap - hd, norm, mx[c], tl);
        if (FSE_isError(hh)) throw std::runtime_error("pyr53: ncount");
        hd += hh;
        FSE_CTable* ct_c = &dw.ct[c * cts];
        if (FSE_isError(FSE_buildCTableU16(ct_c, norm, mx[c], tl))) throw std::runtime_error("pyr53: ctable");
        FSE_CState_t tmpst; FSE_initCState(&tmpst, ct_c);
        stT[c] = (const U16*)tmpst.stateTable;
        sTT[c] = (const FSE_symbolCompressionTransform*)tmpst.symbolTT;
    }

    BIT_CStream_t bc;
    if (FSE_isError(BIT_initCStream(&bc, dst + hd, cap - hd))) throw std::runtime_error("pyr53: bitstream");
    FSE_CState_t st[4]; size_t i = n;
    auto cls_at = [&](size_t idx) -> uint8_t { return (even_w && idx < quad_end) ? dw.qcls[idx >> 2] : dw.kc[idx]; };
    for (size_t j = 0; j < 4; ++j) { --i; FSE_initCState2(&st[i & 3], &dw.ct[cls_at(i) * cts], zp[i]); }
    ptrdiff_t v0 = st[0].value, v1 = st[1].value, v2 = st[2].value, v3 = st[3].value;
    ptrdiff_t* vs[4] = {&v0, &v1, &v2, &v3};

    while (i > 0 && (i & 3)) {
        --i;
        const uint8_t c = cls_at(i);
        ptrdiff_t& v = *vs[i & 3];
        const auto tt = sTT[c][zp[i]];
        const U32 nb = (U32)((v + tt.deltaNbBits) >> 16);
        BIT_addBits(&bc, v, nb);
        v = stT[c][(v >> nb) + tt.deltaFindState];
        if ((i & 3) == 0) BIT_flushBits(&bc);
    }
    const size_t fast_stop = even_w ? quad_end : 0;
    for (; i > fast_stop; i -= 4) {
        { const uint8_t c = cls_at(i - 1); const auto tt = sTT[c][zp[i - 1]]; const U32 nb = (U32)((v3 + tt.deltaNbBits) >> 16); BIT_addBits(&bc, v3, nb); v3 = stT[c][(v3 >> nb) + tt.deltaFindState]; }
        { const uint8_t c = cls_at(i - 2); const auto tt = sTT[c][zp[i - 2]]; const U32 nb = (U32)((v2 + tt.deltaNbBits) >> 16); BIT_addBits(&bc, v2, nb); v2 = stT[c][(v2 >> nb) + tt.deltaFindState]; }
        { const uint8_t c = cls_at(i - 3); const auto tt = sTT[c][zp[i - 3]]; const U32 nb = (U32)((v1 + tt.deltaNbBits) >> 16); BIT_addBits(&bc, v1, nb); v1 = stT[c][(v1 >> nb) + tt.deltaFindState]; }
        { const uint8_t c = cls_at(i - 4); const auto tt = sTT[c][zp[i - 4]]; const U32 nb = (U32)((v0 + tt.deltaNbBits) >> 16); BIT_addBits(&bc, v0, nb); v0 = stT[c][(v0 >> nb) + tt.deltaFindState]; }
        BIT_flushBits(&bc);
    }
    if (even_w) {
        const uint8_t* __restrict qp = dw.qcls;
        for (; i >= 4; i -= 4) {
            const uint8_t c = qp[(i - 4) >> 2];
            const U16* __restrict stTab = stT[c];
            const FSE_symbolCompressionTransform* __restrict symTT = sTT[c];
            const auto tt3 = symTT[zp[i - 1]], tt2 = symTT[zp[i - 2]], tt1 = symTT[zp[i - 3]], tt0 = symTT[zp[i - 4]];
            const U32 nb3 = (U32)((v3 + tt3.deltaNbBits) >> 16);
            const U32 nb2 = (U32)((v2 + tt2.deltaNbBits) >> 16);
            const U32 nb1 = (U32)((v1 + tt1.deltaNbBits) >> 16);
            const U32 nb0 = (U32)((v0 + tt0.deltaNbBits) >> 16);
            BIT_addBits(&bc, v3, nb3); v3 = stTab[(v3 >> nb3) + tt3.deltaFindState];
            BIT_addBits(&bc, v2, nb2); v2 = stTab[(v2 >> nb2) + tt2.deltaFindState];
            BIT_addBits(&bc, v1, nb1); v1 = stTab[(v1 >> nb1) + tt1.deltaFindState];
            BIT_addBits(&bc, v0, nb0); v0 = stTab[(v0 >> nb0) + tt0.deltaFindState];
            BIT_flushBits(&bc);
        }
    }
    st[0].value = v0; st[1].value = v1; st[2].value = v2; st[3].value = v3;
    for (size_t j = 4; j-- > 0;) FSE_flushCState(&bc, &st[j]);
    size_t cs = BIT_closeCStream(&bc);
    if (!cs) throw std::runtime_error("pyr53: overflow");
    o.u8(8); o.var(hd + cs); o.raw(t.data(), hd + cs);
}

static void dec_detail(In& in, int16_t* P, int pi, int W, int H,
                       const std::vector<BandIP>& bs, size_t bi, DetailWork& dw) {
    const BandIP& b = bs[bi];
    const int w = b.w, h = b.h;
    const size_t n = size_t(w) * h;
    const int nc = detail_nc(n);
    if (n < 4) {
        if (in.u8() != 0) throw std::runtime_error("pyr53: detail raw");
        const uint8_t* q = in.take(n * 2); size_t k = 0;
        for (int y = 0; y < h; ++y) { int16_t* r = brow(P, W, b, y); for (int x = 0; x < w; ++x) { uint16_t v; memcpy(&v, q + 2 * k++, 2); r[x] = unzz16(v); } }
        return;
    }
    const size_t ne = size_t(in.var());
    if (ne > n) throw std::runtime_error("pyr53: bad escapes");
    dw.ex.resize(ne);
    for (auto& e : dw.ex) { e = uint32_t(in.var()); if (e + 1023u > 65535u) throw std::runtime_error("pyr53: bad escape val"); }
    size_t je = 0;
    int pw = 0, ph = 0;
    fill_par_kc(dw.pc, P, W, H, pi, bs, bi, nc, dw.kcp, pw, ph);
    dec_ctxsw_init(in, dw.dec, nc, true);

    uint32_t L0 = dw.dec.st[0], L1 = dw.dec.st[1], L2 = dw.dec.st[2], L3 = dw.dec.st[3];
    BIT_DStream_t bd = dw.dec.bd;
    const uint32_t* const* TT = dw.dec.T;
    size_t pos = 0;

    auto dec_one = [&](uint32_t& Lk, const uint32_t* T) -> int16_t {
        const uint32_t e = T[Lk];
        Lk = (e & 0xffffu) + uint32_t(BIT_readBits(&bd, (e >> 16) & 15));
        int16_t val = int16_t(int32_t(e) >> 20);
        if (__builtin_expect(val == -512 && je < ne, 0)) val = unzz16(uint16_t(1023 + dw.ex[je++]));
        return val;
    };

    int y = 0;
    const int q_even_w = w & ~1;
    for (; y + 2 <= h; y += 2) {
        int16_t* r0 = brow(P, W, b, y);
        int16_t* r1 = brow(P, W, b, y + 1);
        const uint8_t* kr = dw.kcp + size_t(std::min(y >> 1, ph - 1)) * pw;
        int x = 0;
        if ((pos & 3) == 0) {
            const int lim_x = std::min(q_even_w, pw * 2);
            for (; x < lim_x; x += 2) {
                BIT_reloadDStream(&bd);
                const uint32_t* T = TT[kr[x >> 1]];
                const uint32_t e0 = T[L0], e1 = T[L1], e2 = T[L2], e3 = T[L3];
                L0 = (e0 & 0xffffu) + uint32_t(BIT_readBits(&bd, (e0 >> 16) & 15));
                L1 = (e1 & 0xffffu) + uint32_t(BIT_readBits(&bd, (e1 >> 16) & 15));
                L2 = (e2 & 0xffffu) + uint32_t(BIT_readBits(&bd, (e2 >> 16) & 15));
                L3 = (e3 & 0xffffu) + uint32_t(BIT_readBits(&bd, (e3 >> 16) & 15));
                r0[x]     = int16_t(int32_t(e0) >> 20);
                r0[x + 1] = int16_t(int32_t(e1) >> 20);
                r1[x]     = int16_t(int32_t(e2) >> 20);
                r1[x + 1] = int16_t(int32_t(e3) >> 20);
            }
            if (__builtin_expect(je < ne, 0)) {
                for (int xi = 0; xi < x; xi += 2) {
                    if (r0[xi]     == -512 && je < ne) r0[xi]     = unzz16(uint16_t(1023 + dw.ex[je++]));
                    if (r0[xi + 1] == -512 && je < ne) r0[xi + 1] = unzz16(uint16_t(1023 + dw.ex[je++]));
                    if (r1[xi]     == -512 && je < ne) r1[xi]     = unzz16(uint16_t(1023 + dw.ex[je++]));
                    if (r1[xi + 1] == -512 && je < ne) r1[xi + 1] = unzz16(uint16_t(1023 + dw.ex[je++]));
                }
            }
            pos += size_t(x) * 2;
        }
        uint32_t* Ls[4] = {&L0, &L1, &L2, &L3};
        for (; x + 2 <= w; x += 2) {
            const uint32_t* T = TT[kr[std::min(x >> 1, pw - 1)]];
            BIT_reloadDStream(&bd);
            r0[x]     = dec_one(*Ls[pos & 3], T); ++pos;
            r0[x + 1] = dec_one(*Ls[pos & 3], T); ++pos;
            r1[x]     = dec_one(*Ls[pos & 3], T); ++pos;
            r1[x + 1] = dec_one(*Ls[pos & 3], T); ++pos;
        }
        if (x < w) {
            const uint32_t* T = TT[kr[std::min(x >> 1, pw - 1)]];
            BIT_reloadDStream(&bd);
            r0[x] = dec_one(*Ls[pos & 3], T); ++pos;
            r1[x] = dec_one(*Ls[pos & 3], T); ++pos;
        }
    }
    if (y < h) {
        int16_t* r0 = brow(P, W, b, y);
        const uint8_t* kr = dw.kcp + size_t(std::min(y >> 1, ph - 1)) * pw;
        uint32_t* Ls[4] = {&L0, &L1, &L2, &L3};
        for (int x = 0; x < w; ++x) {
            BIT_reloadDStream(&bd);
            r0[x] = dec_one(*Ls[pos & 3], TT[kr[std::min(x >> 1, pw - 1)]]); ++pos;
        }
    }
    if (je != ne) throw std::runtime_error("pyr53: escape count mismatch");
}

struct TileWorkspace {
    RawArena arena;
    int16_t* p[3] = {nullptr, nullptr, nullptr};
    std::vector<int16_t> l1;
    std::vector<uint8_t> tmp;
    xf16::Work wk;
    LLWork llw;
    DetailWork dw;

    void prepare(int tw, int th, bool for_encode, int channels) {
        auto align64 = [](size_t v) { return (v + 63u) & ~size_t(63u); };
        const size_t n = size_t(tw) * size_t(th);
        const size_t plane_bytes = align64(n * sizeof(int16_t));
        const size_t par_elems   = ((size_t(tw) + 3u) >> 2) * ((size_t(th) + 3u) >> 2) + 64u;
        const size_t par_bytes   = align64(par_elems * sizeof(int16_t));
        const size_t kcp_bytes   = align64(par_elems);
        const size_t band_elems  = ((size_t(tw) + 1u) >> 1) * ((size_t(th) + 1u) >> 1) + 64u;
        const size_t z_bytes     = for_encode ? align64(band_elems * sizeof(uint16_t)) : 0u;
        const size_t cls_bytes   = for_encode ? align64(band_elems) : 0u;

        const size_t total = plane_bytes * size_t(channels) + par_bytes * 6u + kcp_bytes + z_bytes + cls_bytes * 2u;
        uint8_t* ptr = arena.reserve(total);
        auto take = [&](size_t bytes) -> uint8_t* { uint8_t* r = ptr; ptr += bytes; return r; };

        for (int k = 0; k < channels; ++k) p[k] = reinterpret_cast<int16_t*>(take(plane_bytes));
        for (int k = channels; k < 3; ++k) p[k] = nullptr;
        for (int k = 0; k < 3; ++k) dw.pc.m[k]   = reinterpret_cast<int16_t*>(take(par_bytes));
        for (int k = 0; k < 3; ++k) dw.pc.tmp[k] = reinterpret_cast<int16_t*>(take(par_bytes));
        dw.kcp = take(kcp_bytes);
        if (for_encode) {
            dw.z    = reinterpret_cast<uint16_t*>(take(z_bytes));
            dw.kc   = take(cls_bytes);
            dw.qcls = take(cls_bytes);
        } else {
            dw.z = nullptr; dw.kc = nullptr; dw.qcls = nullptr;
        }
    }

    void release() noexcept {
        arena.release();
        p[0] = p[1] = p[2] = nullptr;
        dw.pc.reset();
        for (int k = 0; k < 3; ++k) { dw.pc.m[k] = nullptr; dw.pc.tmp[k] = nullptr; }
        dw.kcp = nullptr; dw.z = nullptr; dw.kc = nullptr; dw.qcls = nullptr;
        std::vector<int16_t>().swap(l1);
        std::vector<uint8_t>().swap(tmp);
        std::vector<uint32_t>().swap(dw.ex);
        std::vector<unsigned>().swap(dw.cnt);
    }
};

static TileWorkspace& tls_workspace() {
    thread_local TileWorkspace ws;
    return ws;
}

static void encode_tile(const uint8_t* pixels, uint32_t imgW, uint32_t x0, uint32_t y0,
                        int tw, int th, int channels, Out& o, TileWorkspace& ws, Timing* tm, bool strong) {
    ws.prepare(tw, th, true, channels);
    const Pyramid c = make_levels(tw, th);
    const auto bs = make_bands(c);

    const double t0 = tm ? now_s() : 0.0;
    if (channels == 3) {
        for (int y = 0; y < th; ++y) {
            const uint8_t* row = pixels + (size_t(y0 + y) * imgW + x0) * 3u;
            xf16::rct(row, size_t(tw),
                      ws.p[0] + size_t(y) * tw,
                      ws.p[1] + size_t(y) * tw,
                      ws.p[2] + size_t(y) * tw);
        }
    } else {
        for (int y = 0; y < th; ++y) {
            const uint8_t* row = pixels + size_t(y0 + y) * imgW + x0;
            int16_t* dst = ws.p[0] + size_t(y) * tw;
            for (int x = 0; x < tw; ++x) dst[x] = int16_t(row[x]);
        }
    }
    for (int k = 0; k < channels; ++k) fwd_pyramid_ip(ws.p[k], tw, c, ws.wk, ws.l1);
    const double t1 = tm ? now_s() : 0.0;

    ws.dw.pc.reset();
    for (int pi = 0; pi < channels; ++pi) {
        enc_ll(o, ws.p[pi], tw, bs[0], ws.llw, ws.tmp);
        for (size_t bi = 1; bi < bs.size(); ++bi)
            enc_detail(o, ws.p[pi], pi, tw, th, bs, bi, ws.dw, ws.tmp, strong);
    }
    if (tm) { tm->xform_s += t1 - t0; tm->entropy_s += now_s() - t1; }
}

static void decode_tile_into(In& in, uint8_t* out, uint32_t imgW, uint32_t x0, uint32_t y0,
                             int tw, int th, int channels, TileWorkspace& ws, Timing* tm) {
    ws.prepare(tw, th, false, channels);
    const Pyramid c = make_levels(tw, th);
    const auto bs = make_bands(c);

    const double t0 = tm ? now_s() : 0.0;
    ws.dw.pc.reset();
    for (int pi = 0; pi < channels; ++pi) {
        dec_ll(in, ws.p[pi], tw, bs[0], ws.llw);
        for (size_t bi = 1; bi < bs.size(); ++bi)
            dec_detail(in, ws.p[pi], pi, tw, th, bs, bi, ws.dw);
    }
    const double t1 = tm ? now_s() : 0.0;

    for (int k = 0; k < channels; ++k) inv_pyramid_ip(ws.p[k], tw, c, ws.wk, ws.l1);
    if (channels == 3) {
        for (int y = 0; y < th; ++y) {
            uint8_t* row = out + (size_t(y0 + y) * imgW + x0) * 3u;
            xf16::irct(ws.p[0] + size_t(y) * tw,
                       ws.p[1] + size_t(y) * tw,
                       ws.p[2] + size_t(y) * tw,
                       size_t(tw), row);
        }
    } else {
        for (int y = 0; y < th; ++y) {
            uint8_t* row = out + size_t(y0 + y) * imgW + x0;
            const int16_t* src = ws.p[0] + size_t(y) * tw;
            for (int x = 0; x < tw; ++x) row[x] = uint8_t(src[x]);
        }
    }
    if (tm) { tm->entropy_s += t1 - t0; tm->xform_s += now_s() - t1; }
}

} // namespace

bool parse_header(const uint8_t* data, size_t size, Header& out) {
    if (!data || size < 14) return false;
    if (memcmp(data, kMagicRGB, 4) == 0) out.channels = 3;
    else if (memcmp(data, kMagicGray, 4) == 0) out.channels = 1;
    else return false;
    out.width     = get_u32(data + 4);
    out.height    = get_u32(data + 8);
    out.tile_size = get_u16(data + 12);
    if (out.width == 0 || out.height == 0) return false;
    out.tile_sizes.clear();
    if (out.tile_size == 0) {
        out.nx = 1; out.ny = 1;
        out.payload_offset = 14;
        return true;
    }
    out.nx = (out.width  + out.tile_size - 1u) / out.tile_size;
    out.ny = (out.height + out.tile_size - 1u) / out.tile_size;
    const size_t ntiles = size_t(out.nx) * size_t(out.ny);
    const size_t idx_bytes = ntiles * 4u;
    if (size < 14u + idx_bytes) return false;
    out.tile_sizes.resize(ntiles);
    size_t total = 14u + idx_bytes;
    for (size_t i = 0; i < ntiles; ++i) {
        out.tile_sizes[i] = get_u32(data + 14u + i * 4u);
        total += out.tile_sizes[i];
    }
    if (total > size) return false;
    out.payload_offset = 14u + idx_bytes;
    return true;
}

std::vector<uint8_t> encode(const uint8_t* pixels, uint32_t width, uint32_t height,
                            uint16_t tile_size, Timing* timing, bool strong, uint8_t channels) {
    if (!pixels || width == 0 || height == 0 || (channels != 1 && channels != 3))
        throw std::runtime_error("pyr53: invalid dimensions or channels");
    if (timing) { timing->xform_s = 0.0; timing->entropy_s = 0.0; }
    Out o;
    o.b.reserve(size_t(width) * height * channels / 2 + 64);

    o.b.resize(14);
    memcpy(o.b.data(), channels == 3 ? kMagicRGB : kMagicGray, 4);
    put_u32(o.b.data() + 4, width);
    put_u32(o.b.data() + 8, height);
    put_u16(o.b.data() + 12, tile_size);

    TileWorkspace& ws = tls_workspace();
    if (tile_size == 0) {
        encode_tile(pixels, width, 0, 0, int(width), int(height), channels, o, ws, timing, strong);
        return o.b;
    }

    const uint32_t nx = (width  + tile_size - 1u) / tile_size;
    const uint32_t ny = (height + tile_size - 1u) / tile_size;
    const size_t ntiles = size_t(nx) * ny;
    o.b.resize(14u + ntiles * 4u, 0);

    size_t ti = 0;
    for (uint32_t ty = 0; ty < ny; ++ty) {
        const uint32_t y0 = ty * tile_size;
        const int th = int(std::min<uint32_t>(tile_size, height - y0));
        for (uint32_t tx = 0; tx < nx; ++tx) {
            const uint32_t x0 = tx * tile_size;
            const int tw = int(std::min<uint32_t>(tile_size, width - x0));
            const size_t start = o.b.size();
            encode_tile(pixels, width, x0, y0, tw, th, channels, o, ws, timing, strong);
            const size_t len = o.b.size() - start;
            if (len > 0xffffffffu) throw std::runtime_error("pyr53: tile > 4 GiB");
            put_u32(o.b.data() + 14u + ti * 4u, uint32_t(len));
            ++ti;
        }
    }
    return o.b;
}

void decode_into(const uint8_t* data, size_t size, uint8_t* out, size_t out_cap,
                 uint32_t& width, uint32_t& height, Timing* timing) {
    Header hdr;
    if (!parse_header(data, size, hdr)) throw std::runtime_error("pyr53: invalid header");
    const size_t need = size_t(hdr.width) * size_t(hdr.height) * size_t(hdr.channels);
    if (!out || out_cap < need) throw std::runtime_error("pyr53: output buffer too small");
    if (timing) { timing->xform_s = 0.0; timing->entropy_s = 0.0; }
    width = hdr.width; height = hdr.height;
    TileWorkspace& ws = tls_workspace();

    if (hdr.tile_size == 0) {
        In in{data + hdr.payload_offset, data + size};
        decode_tile_into(in, out, width, 0, 0, int(width), int(height), hdr.channels, ws, timing);
        return;
    }

    size_t off = hdr.payload_offset;
    size_t ti = 0;
    for (uint32_t ty = 0; ty < hdr.ny; ++ty) {
        const uint32_t y0 = ty * hdr.tile_size;
        const int th = int(std::min<uint32_t>(hdr.tile_size, height - y0));
        for (uint32_t tx = 0; tx < hdr.nx; ++tx) {
            const uint32_t x0 = tx * hdr.tile_size;
            const int tw = int(std::min<uint32_t>(hdr.tile_size, width - x0));
            const uint32_t tlen = hdr.tile_sizes[ti++];
            In in{data + off, data + off + tlen};
            decode_tile_into(in, out, width, x0, y0, tw, th, hdr.channels, ws, timing);
            off += tlen;
        }
    }
}

std::vector<uint8_t> decode(const uint8_t* data, size_t size,
                            uint32_t& width, uint32_t& height, Timing* timing) {
    Header hdr;
    if (!parse_header(data, size, hdr)) throw std::runtime_error("pyr53: invalid header");
    std::vector<uint8_t> out(size_t(hdr.width) * size_t(hdr.height) * size_t(hdr.channels));
    decode_into(data, size, out.data(), out.size(), width, height, timing);
    return out;
}

bool decode_tile(const uint8_t* data, size_t size, const Header& hdr, uint32_t tile_idx,
                 std::vector<uint8_t>& out, uint32_t& tw, uint32_t& th) {
    const uint32_t ntiles = hdr.nx * hdr.ny;
    if (!data || tile_idx >= ntiles) return false;
    TileWorkspace& ws = tls_workspace();
    if (hdr.tile_size == 0) {
        tw = hdr.width; th = hdr.height;
        out.resize(size_t(tw) * th * hdr.channels);
        In in{data + hdr.payload_offset, data + size};
        decode_tile_into(in, out.data(), tw, 0, 0, int(tw), int(th), hdr.channels, ws, nullptr);
        return true;
    }
    size_t off = hdr.payload_offset;
    for (uint32_t i = 0; i < tile_idx; ++i) off += hdr.tile_sizes[i];
    const uint32_t tlen = hdr.tile_sizes[tile_idx];
    if (off + tlen > size) return false;
    const uint32_t tx = tile_idx % hdr.nx, ty = tile_idx / hdr.nx;
    const uint32_t x0 = tx * hdr.tile_size, y0 = ty * hdr.tile_size;
    tw = std::min<uint32_t>(hdr.tile_size, hdr.width - x0);
    th = std::min<uint32_t>(hdr.tile_size, hdr.height - y0);
    out.resize(size_t(tw) * th * hdr.channels);
    In in{data + off, data + off + tlen};
    decode_tile_into(in, out.data(), tw, 0, 0, int(tw), int(th), hdr.channels, ws, nullptr);
    return true;
}

void release_thread_workspace() noexcept {
    tls_workspace().release();
}

} // namespace pyr53
