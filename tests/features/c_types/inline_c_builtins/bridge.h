#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef float BuiltinF4 __attribute__((ext_vector_type(4)));
typedef int32_t BuiltinI4 __attribute__((ext_vector_type(4)));
typedef uint32_t BuiltinU4 __attribute__((ext_vector_type(4)));

static inline int64_t cb_test_overflow(int64_t a, int64_t b) {
    int64_t s = 0, d = 0, m = 0;
    uint64_t u = 0;
    int8_t narrow = 0;
    bool o1 = __builtin_add_overflow(a, b, &s);
    bool o2 = __builtin_sub_overflow(a, b, &d);
    bool o3 = __builtin_mul_overflow(a, b, &m);
    bool o4 = __builtin_mul_overflow(INT64_MIN, -1, &u);
    bool o5 = __builtin_add_overflow(100, 50, &narrow);
    unsigned co = 0;
    unsigned sum = __builtin_addc(0xffffffffu, 1u, 1u, &co);
    return (o1 ? 1 : 0) + (o2 ? 2 : 0) + (o3 ? 4 : 0) + (o4 ? 8 : 0) + (o5 ? 16 : 0)
         + (s == 0 ? 0 : 32) + (u == (1ULL << 63) ? 64 : 0) + (narrow == -106 ? 128 : 0)
         + (sum == 1u && co == 1u ? 256 : 0);
}

static inline uint64_t cb_test_bits(uint32_t x, uint64_t y) {
    uint64_t r = 0;
    r += (uint64_t)__builtin_clzg(0u, 32) + (uint64_t)__builtin_ctzg(0u, 32) + (uint64_t)__builtin_popcountg(x);
    r += (uint64_t)__builtin_clzs((uint16_t)0x0080u) + (uint64_t)__builtin_ctzs((uint16_t)0x0080u);
    r += (uint64_t)__builtin_ffs((int)x) + (uint64_t)__builtin_clrsb((int)x) + (uint64_t)__builtin_parity(x);
    r += (uint64_t)__builtin_bitreverse8(0xB4u);
    r += (uint64_t)(__builtin_rotateleft32(0x12345678u, 8) == 0x34567812u);
    r += (uint64_t)(__builtin_rotateright64(0x0123456789abcdefULL, 4) == 0xf0123456789abcdeULL);
    r += (uint64_t)__builtin_abs(-42) + (uint64_t)__builtin_arm_clz(x) + (uint64_t)__builtin_arm_cls(x);
    r += (uint64_t)(__builtin_arm_rbit(0x80000001u) == 0x80000001u);
    r += (uint64_t)(__builtin_arm_crc32w(0u, x) ^ __builtin_arm_crc32cw(0u, y ? (uint32_t)y : 1u));
    __builtin_arm_nop();
    return r;
}

static inline int32_t cb_test_fp(double a, double b) {
    float qn = __builtin_nanf("");
    int32_t r = 0;
    r += __builtin_isnan((double)qn) ? 1 : 0;
    r += __builtin_isinf(__builtin_inf()) ? 2 : 0;
    r += __builtin_isinf_sign(-__builtin_inf()) == -1 ? 4 : 0;
    r += __builtin_isfinite(a) ? 8 : 0;
    r += __builtin_isnormal(a) ? 16 : 0;
    r += __builtin_signbit(-0.0) ? 32 : 0;
    r += __builtin_fpclassify(1, 2, 3, 4, 5, a) == 3 ? 64 : 0;
    r += __builtin_isgreater(a, b) ? 128 : 0;
    r += __builtin_isunordered(a, (double)qn) ? 256 : 0;
    r += __builtin_roundeven(2.5) == 2.0 && __builtin_roundeven(3.5) == 4.0 ? 512 : 0;
    r += __builtin_fdim(5.0, 2.0) == 3.0 && __builtin_fdim(2.0, 5.0) == 0.0 ? 1024 : 0;
    r += __builtin_powi(2.0, 5) == 32.0 && __builtin_powi(2.0, -2) == 0.25 ? 2048 : 0;
    r += __builtin_lround(2.5) == 3 && __builtin_arm_jcvt(4294967297.5) == 1 ? 4096 : 0;
    r += __builtin_fmod(7.5, 2.0) == 1.5 ? 8192 : 0;
    return r;
}

static inline int32_t cb_test_mem_str(void) {
    char buf[32];
    __builtin_memset(buf, 'A', 8);
    __builtin_bzero(buf + 8, 24);
    char dst[32];
    char *end = (char *)__builtin_mempcpy(dst, buf, 8);
    *end = 0;
    int32_t r = 0;
    r += __builtin_memcmp(buf, dst, 8) == 0 ? 1 : 0;
    r += __builtin_strlen(dst) == 8 ? 2 : 0;
    char s[32];
    __builtin_strcpy(s, "hello");
    __builtin_strcat(s, "_world");
    r += __builtin_strcmp(s, "hello_world") == 0 ? 4 : 0;
    r += __builtin_strcasecmp(s, "HELLO_WORLD") == 0 ? 8 : 0;
    r += __builtin_strstr(s, "wor") == s + 6 ? 16 : 0;
    r += __builtin_strrchr(s, 'l') == s + 9 ? 32 : 0;
    r += __builtin_strspn(s, "helo") == 5 ? 64 : 0;
    r += __builtin_strcspn(s, "_") == 5 ? 128 : 0;
    char cbuf[16];
    char *cp = (char *)__builtin___memccpy_chk(cbuf, s, '_', 16, __builtin_object_size(cbuf, 0));
    r += (cp == cbuf + 6) ? 256 : 0;
    char lbuf[8];
    size_t l = __builtin___strlcpy_chk(lbuf, s, sizeof lbuf, __builtin_object_size(lbuf, 0));
    r += (l == 11 && __builtin_strcmp(lbuf, "hello_w") == 0) ? 512 : 0;
    return r;
}

static inline int32_t cb_test_hints_and_vec(int32_t x) {
    int side = 0;
    __builtin_assume(++side > 0);
    __builtin_prefetch(&x, 0, 3);
    int32_t *p = (int32_t *)__builtin_assume_aligned(&x, 4);
    int32_t e = (int32_t)__builtin_expect_with_probability(*p, 7, 0.9);
    int32_t u = (int32_t)__builtin_unpredictable(e);
    int32_t tc = __builtin_types_compatible_p(int32_t, const int32_t)
               + __builtin_types_compatible_p(int32_t, uint32_t) * 2;
    int32_t ch = __builtin_choose_expr(1, u + 1, (void)&x);
    BuiltinI4 a = {INT32_MAX, -10, 5, 20};
    BuiltinI4 b = {10, -20, 3, -5};
    BuiltinI4 sat = __builtin_elementwise_add_sat(a, b);
    BuiltinI4 mn = __builtin_elementwise_min(a, b);
    BuiltinU4 ua = {0x0fu, 0xf0u, 0xffu, 0u};
    int32_t pc = (int32_t)__builtin_reduce_add(__builtin_elementwise_popcount(ua));
    BuiltinF4 fa = {1.5f, -2.5f, 3.5f, 4.5f};
    float rm = __builtin_reduce_max(__builtin_elementwise_roundeven(fa));
    return (side == 0 ? 1 : 0) + (ch == x + 1 ? 2 : 0) + (tc == 1 ? 4 : 0)
         + (sat.x == INT32_MAX && sat.y == -30 ? 8 : 0)
         + (__builtin_reduce_min(mn) == -20 ? 16 : 0)
         + (pc == 16 ? 32 : 0)
         + (rm == 4.0f ? 64 : 0);
}
