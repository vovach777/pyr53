#pragma once
// Reversible integer 5/3 wavelet (JPEG 2000) & RCT on int16 planes.
// AVX2 fast path when compiled with __AVX2__, portable bit-exact scalar fallback otherwise.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__AVX2__) && !defined(PYR53_SCALAR_ONLY)
#include <immintrin.h>
#define PYR53_HAS_AVX2 1
#endif

namespace pyr53 {
namespace xf16 {

#ifdef PYR53_HAS_AVX2
static inline __m256i ld(const int16_t* p) { return _mm256_loadu_si256((const __m256i*)p); }
static inline void st(int16_t* p, __m256i v) { _mm256_storeu_si256((__m256i*)p, v); }
#endif

static inline void split(const int16_t* x, int n, int16_t* E, int16_t* O) {
    int i = 0;
#ifdef PYR53_HAS_AVX2
    for (; i + 32 <= n; i += 32) {
        __m256i a = ld(x + i), b = ld(x + i + 16);
        __m256i ea = _mm256_srai_epi32(_mm256_slli_epi32(a, 16), 16);
        __m256i eb = _mm256_srai_epi32(_mm256_slli_epi32(b, 16), 16);
        __m256i oa = _mm256_srai_epi32(a, 16), ob = _mm256_srai_epi32(b, 16);
        st(E + i / 2, _mm256_permute4x64_epi64(_mm256_packs_epi32(ea, eb), 0xD8));
        st(O + i / 2, _mm256_permute4x64_epi64(_mm256_packs_epi32(oa, ob), 0xD8));
    }
#endif
    for (; i < n; i++) (i & 1 ? O : E)[i >> 1] = x[i];
}

static inline void merge(const int16_t* E, const int16_t* O, int n, int16_t* x) {
    int i = 0;
#ifdef PYR53_HAS_AVX2
    for (; i + 32 <= n; i += 32) {
        __m256i e = ld(E + i / 2), o = ld(O + i / 2);
        __m256i lo = _mm256_unpacklo_epi16(e, o), hi = _mm256_unpackhi_epi16(e, o);
        st(x + i, _mm256_permute2x128_si256(lo, hi, 0x20));
        st(x + i + 16, _mm256_permute2x128_si256(lo, hi, 0x31));
    }
#endif
    for (; i < n; i++) x[i] = (i & 1 ? O : E)[i >> 1];
}

static inline void predict_to(int16_t* out, const int16_t* O, const int16_t* E, int ne, int no, int sign) {
    int i = 0;
#ifdef PYR53_HAS_AVX2
    const int last = (no < ne) ? no : no - 1;
    for (; i + 16 <= last; i += 16) {
        __m256i p = _mm256_srai_epi16(_mm256_add_epi16(ld(E + i), ld(E + i + 1)), 1);
        __m256i o = ld(O + i);
        st(out + i, sign > 0 ? _mm256_sub_epi16(o, p) : _mm256_add_epi16(o, p));
    }
#endif
    for (; i < no; i++) {
        int b = (i + 1 < ne) ? E[i + 1] : E[i];
        int p = (E[i] + b) >> 1;
        out[i] = int16_t(sign > 0 ? O[i] - p : O[i] + p);
    }
}

static inline void update_to(int16_t* out, const int16_t* E, const int16_t* O, int ne, int no, int sign) {
    auto one = [&](int idx) {
        int dl = O[idx > 0 ? idx - 1 : 0], dc = O[idx < no ? idx : no - 1];
        int u = (dl + dc + 2) >> 2;
        out[idx] = int16_t(sign > 0 ? E[idx] + u : E[idx] - u);
    };
    one(0);
    int i = 1;
#ifdef PYR53_HAS_AVX2
    const __m256i two = _mm256_set1_epi16(2);
    const int end = std::min(ne, no);
    for (; i + 16 <= end; i += 16) {
        __m256i u = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(ld(O + i - 1), ld(O + i)), two), 2);
        __m256i e = ld(E + i);
        st(out + i, sign > 0 ? _mm256_add_epi16(e, u) : _mm256_sub_epi16(e, u));
    }
#endif
    for (; i < ne; i++) one(i);
}

static inline void fwd_row(int16_t* x, int n, int16_t* tE, int16_t* tO) {
    if (n < 2) return;
    int ne = (n + 1) / 2, no = n / 2;
    split(x, n, tE, tO);
    predict_to(x + ne, tO, tE, ne, no, +1);
    update_to(x, tE, x + ne, ne, no, +1);
}

static inline void inv_row(int16_t* x, int n, int16_t* tE, int16_t* tO) {
    if (n < 2) return;
    int ne = (n + 1) / 2, no = n / 2;
    update_to(tE, x, x + ne, ne, no, -1);
    predict_to(tO, x + ne, tE, ne, no, -1);
    merge(tE, tO, n, x);
}

static inline void vrow_pred(int16_t* o, const int16_t* a, const int16_t* b, int w, int sign) {
    int x = 0;
#ifdef PYR53_HAS_AVX2
    for (; x + 16 <= w; x += 16) {
        __m256i p = _mm256_srai_epi16(_mm256_add_epi16(ld(a + x), ld(b + x)), 1);
        __m256i v = ld(o + x);
        st(o + x, sign > 0 ? _mm256_sub_epi16(v, p) : _mm256_add_epi16(v, p));
    }
#endif
    for (; x < w; x++) {
        int p = (a[x] + b[x]) >> 1;
        o[x] = int16_t(sign > 0 ? o[x] - p : o[x] + p);
    }
}

static inline void vrow_upd(int16_t* e, const int16_t* a, const int16_t* b, int w, int sign) {
    int x = 0;
#ifdef PYR53_HAS_AVX2
    const __m256i two = _mm256_set1_epi16(2);
    for (; x + 16 <= w; x += 16) {
        __m256i u = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(ld(a + x), ld(b + x)), two), 2);
        __m256i v = ld(e + x);
        st(e + x, sign > 0 ? _mm256_add_epi16(v, u) : _mm256_sub_epi16(v, u));
    }
#endif
    for (; x < w; x++) {
        int u = (a[x] + b[x] + 2) >> 2;
        e[x] = int16_t(sign > 0 ? e[x] + u : e[x] - u);
    }
}

struct Work { std::vector<int16_t> E, O; };

static inline void fwd2_ip(int16_t* P, size_t S, int w, int h, Work& k) {
    if ((int)k.E.size() < w + 32) { k.E.resize(w + 32); k.O.resize(w + 32); }
    for (int y = 0; y < h; y++) fwd_row(P + (size_t)y * S, w, k.E.data(), k.O.data());
    if (h < 2) return;
    const int ne = (h + 1) / 2, no = h / 2;
    auto R = [&](int r) { return P + (size_t)r * S; };
    for (int i = 0; i < no; i++) vrow_pred(R(2 * i + 1), R(2 * i), R(2 * i + 2 < h ? 2 * i + 2 : 2 * i), w, +1);
    for (int i = 0; i < ne; i++) vrow_upd(R(2 * i), R(2 * (i > 0 ? i - 1 : 0) + 1), R(2 * (i < no ? i : no - 1) + 1), w, +1);
}

static inline void inv2_ip(int16_t* P, size_t S, int w, int h, Work& k) {
    if (h >= 2) {
        const int ne = (h + 1) / 2, no = h / 2;
        auto R = [&](int r) { return P + (size_t)r * S; };
        for (int i = 0; i < ne; i++) vrow_upd(R(2 * i), R(2 * (i > 0 ? i - 1 : 0) + 1), R(2 * (i < no ? i : no - 1) + 1), w, -1);
        for (int i = 0; i < no; i++) vrow_pred(R(2 * i + 1), R(2 * i), R(2 * i + 2 < h ? 2 * i + 2 : 2 * i), w, -1);
    }
    if ((int)k.E.size() < w + 32) { k.E.resize(w + 32); k.O.resize(w + 32); }
    for (int y = 0; y < h; y++) inv_row(P + (size_t)y * S, w, k.E.data(), k.O.data());
}

// Reversible Color Transform (JPEG 2000): Y = (R+2G+B)>>2, U = B-G, V = R-G
static inline void rct(const uint8_t* rgb, size_t n, int16_t* Y, int16_t* U, int16_t* V) {
    for (size_t i = 0; i < n; i++) {
        int R = rgb[3 * i], G = rgb[3 * i + 1], B = rgb[3 * i + 2];
        Y[i] = int16_t((R + 2 * G + B) >> 2);
        U[i] = int16_t(B - G);
        V[i] = int16_t(R - G);
    }
}

static inline void irct(const int16_t* Y, const int16_t* U, const int16_t* V, size_t n, uint8_t* rgb) {
    for (size_t i = 0; i < n; i++) {
        int G = Y[i] - ((U[i] + V[i]) >> 2);
        rgb[3 * i]     = uint8_t(V[i] + G);
        rgb[3 * i + 1] = uint8_t(G);
        rgb[3 * i + 2] = uint8_t(U[i] + G);
    }
}

} // namespace xf16
} // namespace pyr53
