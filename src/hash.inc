/* Selected platform routines adapted from SFBuildv2, revision 1d90ad9. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
/* BLAKE2b-256 (RFC 7693): incremental digest, no external dependencies. */
typedef struct {
    uint64_t h[8], total;
    unsigned char b[128];
    size_t n;
} sf_priv_Hash;
static const uint64_t sf_priv_iv[] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};
static const unsigned char sf_priv_sigma[10][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
    {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
    {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};
static uint64_t sf_priv_rotr(uint64_t x, unsigned n) {
    return (x >> n) | (x << (64 - n));
}

static uint64_t sf_priv_le64(const unsigned char *p) {
    uint64_t x = 0;
    for (int i = 0; i < 8; i++)
        x |= (uint64_t)p[i] << (8 * i);
    return x;
}

static void sf_priv_mix(uint64_t *v, int a, int b, int c, int d, uint64_t x, uint64_t y) {
    v[a] += v[b] + x;
    v[d] = sf_priv_rotr(v[d] ^ v[a], 32);
    v[c] += v[d];
    v[b] = sf_priv_rotr(v[b] ^ v[c], 24);
    v[a] += v[b] + y;
    v[d] = sf_priv_rotr(v[d] ^ v[a], 16);
    v[c] += v[d];
    v[b] = sf_priv_rotr(v[b] ^ v[c], 63);
}

static void sf_priv_block_scalar(sf_priv_Hash *h, const unsigned char *block, bool final) {
    uint64_t m[16], v[16];
    for (int i = 0; i < 16; i++)
        m[i] = sf_priv_le64(block + 8 * i);
    memcpy(v, h->h, 64);
    memcpy(v + 8, sf_priv_iv, 64);
    v[12] ^= h->total;
    if (final)
        v[14] = ~v[14];
    for (int i = 0; i < 12; i++) {
        const unsigned char *s = sf_priv_sigma[i % 10];
        sf_priv_mix(v, 0, 4, 8, 12, m[s[0]], m[s[1]]);
        sf_priv_mix(v, 1, 5, 9, 13, m[s[2]], m[s[3]]);
        sf_priv_mix(v, 2, 6, 10, 14, m[s[4]], m[s[5]]);
        sf_priv_mix(v, 3, 7, 11, 15, m[s[6]], m[s[7]]);
        sf_priv_mix(v, 0, 5, 10, 15, m[s[8]], m[s[9]]);
        sf_priv_mix(v, 1, 6, 11, 12, m[s[10]], m[s[11]]);
        sf_priv_mix(v, 2, 7, 8, 13, m[s[12]], m[s[13]]);
        sf_priv_mix(v, 3, 4, 9, 14, m[s[14]], m[s[15]]);
    }
    for (int i = 0; i < 8; i++)
        h->h[i] ^= v[i] ^ v[i + 8];
}

/* AVX2 is isolated from the baseline ISA. GCC runtime detection
   includes OS support for YMM state. Other targets retain the scalar path.
   Define SF_BUILD_NO_SIMD to force the portable implementation.
   Clang defaults to scalar to avoid the libgcc CPU dispatch dependency. */
// clang-format off
#if !defined(SF_BUILD_NO_SIMD) && (defined(__x86_64__) || defined(__i386__)) \
    && defined(__GNUC__) && !defined(__clang__) && !defined(_MSC_VER)
// clang-format on
#include <immintrin.h>
#define SF_PRIV_AVX2 __attribute__((target("avx2")))

/* MinGW GCC can misalign the stack slots for by-value __m256i arguments
   at -O0. Keep this helper inside the AVX2 block on Win64. */
#if defined(__MINGW64__) && defined(__GNUC__) && !defined(__clang__)
__attribute__((__always_inline__))
#endif
static SF_PRIV_AVX2 inline void sf_priv_mix4(__m256i *a, __m256i *b, __m256i *c, __m256i *d,
                                             __m256i x, __m256i y) {
    __m256i t;
    *a = _mm256_add_epi64(_mm256_add_epi64(*a, *b), x);
    t = _mm256_xor_si256(*d, *a);
    *d = _mm256_shuffle_epi32(t, 0xb1);
    *c = _mm256_add_epi64(*c, *d);
    t = _mm256_xor_si256(*b, *c);
    *b = _mm256_or_si256(_mm256_srli_epi64(t, 24), _mm256_slli_epi64(t, 40));
    *a = _mm256_add_epi64(_mm256_add_epi64(*a, *b), y);
    t = _mm256_xor_si256(*d, *a);
    *d = _mm256_or_si256(_mm256_srli_epi64(t, 16), _mm256_slli_epi64(t, 48));
    *c = _mm256_add_epi64(*c, *d);
    t = _mm256_xor_si256(*b, *c);
    *b = _mm256_or_si256(_mm256_srli_epi64(t, 63), _mm256_slli_epi64(t, 1));
}

static SF_PRIV_AVX2 void sf_priv_block_avx2(sf_priv_Hash *h, const unsigned char *block,
                                            bool final) {
    uint64_t m[16];
    memcpy(m, block, sizeof m); /* x86 is little-endian */
    __m256i a, b, c, d, ha, hb;
    memcpy(&ha, h->h, 32);
    memcpy(&hb, h->h + 4, 32);
    a = ha;
    b = hb;
    memcpy(&c, sf_priv_iv, 32);
    memcpy(&d, sf_priv_iv + 4, 32);
    d = _mm256_xor_si256(d, _mm256_setr_epi64x((long long)h->total, 0, final ? -1LL : 0LL, 0));
    for (int i = 0; i < 12; i++) {
        const unsigned char *s = sf_priv_sigma[i % 10];
        sf_priv_mix4(&a, &b, &c, &d, _mm256_setr_epi64x(m[s[0]], m[s[2]], m[s[4]], m[s[6]]),
                     _mm256_setr_epi64x(m[s[1]], m[s[3]], m[s[5]], m[s[7]]));
        b = _mm256_permute4x64_epi64(b, 0x39);
        c = _mm256_permute4x64_epi64(c, 0x4e);
        d = _mm256_permute4x64_epi64(d, 0x93);
        sf_priv_mix4(&a, &b, &c, &d, _mm256_setr_epi64x(m[s[8]], m[s[10]], m[s[12]], m[s[14]]),
                     _mm256_setr_epi64x(m[s[9]], m[s[11]], m[s[13]], m[s[15]]));
        b = _mm256_permute4x64_epi64(b, 0x93);
        c = _mm256_permute4x64_epi64(c, 0x4e);
        d = _mm256_permute4x64_epi64(d, 0x39);
    }
    a = _mm256_xor_si256(ha, _mm256_xor_si256(a, c));
    b = _mm256_xor_si256(hb, _mm256_xor_si256(b, d));
    memcpy(h->h, &a, 32);
    memcpy(h->h + 4, &b, 32);
}
#undef SF_PRIV_AVX2
#endif

static void sf_priv_block(sf_priv_Hash *h, const unsigned char *block, bool final) {
    // clang-format off
#if !defined(SF_BUILD_NO_SIMD) && (defined(__x86_64__) || defined(__i386__)) \
    && defined(__GNUC__) && !defined(__clang__) && !defined(_MSC_VER)
    // clang-format on
    if (__builtin_cpu_supports("avx2")) {
        sf_priv_block_avx2(h, block, final);
        return;
    }
#endif
    sf_priv_block_scalar(h, block, final);
}

static sf_priv_Hash sf_priv_hash_init(void) {
    sf_priv_Hash h = {0};
    memcpy(h.h, sf_priv_iv, 64);
    h.h[0] ^= 0x01010020;
    return h;
}

static void sf_priv_hash_add(sf_priv_Hash *h, const void *p, size_t n) {
    const unsigned char *s = p;
    if (!n)
        return;
    const size_t width = sizeof h->b;
    if (h->n) {
        size_t space = width - h->n;
        if (n <= space) {
            memcpy(h->b + h->n, s, n);
            h->n += n;
            return;
        }
        if (space) {
            memcpy(h->b + h->n, s, space);
            s += space;
            n -= space;
        }
        h->total += width;
        sf_priv_block(h, h->b, false);
    }
    /* Only compress a block when another byte follows it. BLAKE2b must
       mark the last block final even when it is exactly full. */
    while (n > width) {
        h->total += width;
        sf_priv_block(h, s, false);
        s += width;
        n -= width;
    }
    memcpy(h->b, s, n);
    h->n = n;
}

static void sf_priv_hash_end(sf_priv_Hash *h, unsigned char out[32]) {
    h->total += h->n;
    memset(h->b + h->n, 0, 128 - h->n);
    sf_priv_block(h, h->b, true);
    for (int i = 0; i < 32; i++)
        out[i] = (unsigned char)(h->h[i / 8] >> (8 * (i % 8)));
}
