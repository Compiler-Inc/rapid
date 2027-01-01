/*
 * cases.m: C as headers may write it, for what the headers of the SDK do not have or have only once. Preprocessed and
 * given to lower_test like they are. obj_* run on counted objects; ptr_* is the same body on plain pointers. A function
 * whose name begins with bad_ has to be refused.
 */
typedef __typeof__(sizeof(0)) size_t;
typedef signed char int8_t;
typedef unsigned char uint8_t;
typedef short int16_t;
typedef unsigned short uint16_t;
typedef int int32_t;
typedef unsigned int uint32_t;
typedef long long int64_t;
typedef unsigned long long uint64_t;
#define IN static inline

/* ---- Conversions ---- */
IN int8_t narrow8(int64_t a) { return a; }
IN uint16_t narrow16(double a) { return (uint16_t)(int)(a / 100); }
IN int64_t widen(int8_t a, uint8_t b, int16_t c, uint16_t d) { return a * 3 + b - c * (int64_t)d; }
IN uint64_t mixed(int32_t a, uint32_t b) { return (a < b) + (a > -1 ? a : b); }
IN int compare_mixed(int64_t a, uint32_t b, uint64_t c) { return (a < b) | (a < c) << 1 | (b >= c) << 2; }
IN _Bool to_bool(double a, float b, int c, void *p) { return ((_Bool)a & (_Bool)b) | (c && p); }
IN float from_ints(int8_t a, uint8_t b, int32_t c, uint32_t d) { return (float)a + b + (float)c + d; }
IN double from_longs(int64_t a, uint64_t b) { return (double)a + (double)b; }
IN float float_of_longs(int64_t a, uint64_t b) { return (float)a - (float)b; }
IN int64_t from_double(double a) { return a > -1e18 && a < 1e18 ? (int64_t)a : 7; }
IN uint32_t from_float(float a) { return a >= 0 && a < 4e9f ? (uint32_t)a : 9u; }
IN char chars(char c) { return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c == '\n' ? '\t' : '\x41'; }
IN size_t sizes(void) { struct S { char a; double b; short c[3]; }; return sizeof(struct S) + _Alignof(double) + sizeof "abc"[0] + sizeof(int[4]); }
IN int four(void) { return 'abcd'; }
IN int escapes(int a) { return "\E[0m\e\q"[(a & 7) % 7] * 256 + '\E'; }
IN uint64_t literals(void) { return 0xFFFFFFFF + 1 + 0x7fffffffffffffff + 010 + 0b101 + 4294967296 + 1ull; }
IN double hex_floats(double a) { return a * 0x1.8p3 + 1e-3 + .5 + 2.f + 1.; }

/* ---- Integers ---- */
IN int divide(int a, int b) { return b ? a / b + a % b : -1; }
IN uint8_t small_ops(uint8_t a, uint8_t b) { return (a + b) >> 1; }
IN int shifts(int a, unsigned b) { return (a << (b & 31)) ^ (a >> (b & 31)); }
IN uint32_t rotate(uint32_t v, uint32_t n) { n &= 31; return n ? v << n | v >> (32 - n) : v; }
IN int64_t long_shift(int64_t a, int8_t n) { return a >> (n & 63); }
IN int logic(int a, int b, int c) { return (a && b) || !(c || !a); }
IN int nots(int a, double d, void *p) { return !a + !d * 2 + !p * 4 + ~a + !!a; }
IN int bits_of(uint32_t a, uint64_t b) { return a && b ? __builtin_clz(a) + __builtin_ctzll(b) + __builtin_popcountll(b) : 0; }
IN uint64_t swaps(uint16_t a, uint32_t b, uint64_t c) { return __builtin_bswap16(a) + __builtin_bswap32(b) + __builtin_bswap64(c); }
IN int wraps(int a) { return a * 1103515245 + 12345; }
IN unsigned minus(unsigned a) { return -a; }

/* ---- Products and sums ---- */
IN double fuse_left(double a, double b, double c) { return a * b + c; }
IN double fuse_right(double a, double b, double c) { return c - a * b; }
IN float fuse_both(float a, float b, float c, float d) { return a * b - c * d; }
IN float fuse_minus(float a, float b, float c) { return -(a * b) + c; }
IN float fuse_minus_right(float a, float b, float c) { return c - -(a * b); }
IN float fuse_three(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
IN float no_fuse(float a, float b, float c) { float p = a * b; return p + c; }
IN double no_fuse_cast(float a, float b, double c) { return a * b + c; }
IN double fuse_assign(double a, double b, double c) { c += a * b; c -= b * a; return c; }
#pragma STDC FP_CONTRACT OFF
IN double apart_left(double a, double b, double c) { return a * b + c; }
IN float apart_both(float a, float b, float c, float d) { return a * b - -(c * d); }
IN double apart_assign(double a, double b, double c) { c += a * b; c -= b * a; return c; }
#pragma STDC FP_CONTRACT ON
static const float third = 0.333333f, tenth = 0.1f;
IN float fuse_constants(float a) { return third * tenth + a; }
IN float fuse_local_constants(float a) { const float x = 0.333333f, y = 0.1f; return x * y + a; }
IN float fuse_const_struct(float a) { const struct { float x, y; } s = {0.333333f, 0.1f}; return s.x * s.y + a; }
IN float fuse_const_pointer(float a) { const float x = 0.333333f, y = 0.1f; const float *p = &x; return *p * y + a; }
IN float fuse_static_constants(float a) { static const float x = 0.333333f, y = 0.1f; return x * y + a; }
IN float fold_constants(float a) { return 0.333333f * 0.1f + a; }
IN float divide_floats(float a, float b) { return a / b - 1 / a; }
IN double absolute(double a, float b) { return __builtin_fabs(a) + __builtin_fabsf(b); }

/* ---- Structs ---- */
typedef struct Point { double x, y; } Point;
typedef struct Rect { Point origin; struct { double w, h; } size; } Rect;
typedef union Mix { struct { float a, b, c, d; }; float m[4]; uint32_t u[4]; } Mix;
typedef struct Bits { unsigned a : 3; int b : 5; unsigned c : 13; unsigned : 0; uint64_t d : 40; _Bool e : 1; uint8_t f; } Bits;
typedef struct Big { int64_t v[20]; int8_t tail[5]; } Big;
#pragma pack(push, 1)
typedef struct Packed { uint8_t a; uint32_t b; uint16_t c; uint64_t d; } Packed;
#pragma pack(pop)
typedef struct Tight { uint8_t a; uint32_t b; } __attribute__((packed)) Tight;
typedef struct Aligned { float a[4]; char b; } __attribute__((aligned(16))) Aligned;
typedef struct Mixed { uint8_t kind; union { int32_t i; float f; uint8_t raw[7]; }; int16_t end; } Mixed;

IN Point point(double x, double y) { Point p; p.x = x; p.y = y; return p; }
IN Point add(Point a, Point b) { return (Point){a.x + b.x, a.y + b.y}; }
IN Rect rect(Point p, double w) { Rect r = {p, {.h = w * 2, .w = w}}; return r; }
IN Rect nested(double a) { return (Rect){.size.h = a, .origin = {.y = a + 1}}; }
IN Rect flat(double a) { return (Rect){a, a * 2, a * 3, a * 4}; }
IN double corner(Rect r) { return add(r.origin, (Point){r.size.w, r.size.h}).x + rect(point(1, 2), 3).size.h; }
IN Mix mix(float a) { Mix m = {{a, a * 2, a * 3}}; m.m[3] = m.a + m.m[1]; return m; }
IN Mix mix_array(uint32_t a) { return (Mix){.u = {a, [2] = a + 1}}; }
IN uint32_t mix_bits(Mix m, int i) { return m.u[i & 3] ^ (uint32_t)m.m[i & 3 ^ 3] * 0; }
IN Bits bits(unsigned a, int b, uint64_t d) { Bits s = {a, b, .d = d, .e = a & 1, .f = b}; s.c = a * 7; return s; }
IN int64_t read_bits(Bits s) { return s.a + s.b * 10 + s.c * 100 + s.d + s.e; }
IN int change_bits(Bits *s, int v) { s->a += v; int r = s->b = v; s->c++; s->d -= 2; s->e = v; return r + s->a-- + --s->b; }
IN Big big(int64_t a) { Big b = {{a, a + 1, [19] = a}, {1, 2}}; b.v[5] = 5; return b; }
IN int64_t sum_big(Big b, int n) { return b.v[n & 15] + b.tail[n & 3] + big(n).v[1]; }
IN Packed packed(uint32_t a) { Packed p = {.b = a, .d = (uint64_t)a << 20}; p.c = a; p.a = 0xEE; return p; }
IN uint64_t read_packed(const Packed *p, Tight t) { return p->a + p->b + p->c + p->d + t.b; }
IN Mixed make_mixed(int a) { Mixed m = {.kind = a, .i = a * 3, .end = 9}; if (a & 1) m.f = 1.5f; return m; }
IN Aligned aligned(float a, char b) { Aligned x = {{a, 2, 3}, b}, y = x; y.a[3] = x.a[0]; return y; }
IN float read_aligned(Aligned x, int i) { x.a[i & 3] += 1; Aligned *p = &x; return p->a[i & 3] + p->b + ((size_t)p & 15); }
IN Point pick_point(int c, Point a, Point b) { return c > 0 ? a : c < -4 ? point(1, 2) : b; }
IN void swap_points(Point *a, Point *b) { Point t = *a; *a = *b; *b = t; }
IN Point *next_point(Point *p, int n) { return &p[n] + 1; }
IN int empty_struct_size(void) { struct None {}; return sizeof(struct None); }

/* ---- Pointers ---- */
IN long distance(const Point *a, int n) { const Point *b = a + n; return b - a + ((const char *)b - (const char *)a); }
IN int order(const char *a, int n) { const char *b = a + n; return (a < b) + (a <= b) * 2 + (a == b) * 4 + (b != 0) * 8; }
IN int walk(const uint8_t *p) { int s = *p++; s += *p++ * 2; s += *--p * 3; p += 4; p -= 2; return s + *p + p[-1] + 1[p]; }
IN uint32_t load32(const void *p, size_t at) { return *(const uint32_t *)((const uint8_t *)p + at); }
IN void store16(void *p, uint16_t v) { ((uint16_t *)p)[1] = v; *(uint8_t *)p ^= 0x5a; }
IN uint32_t copied(const uint8_t *p) { uint32_t v; __builtin_memcpy(&v, p, sizeof v); __builtin_memmove((char *)&v + 1, &v, 2); return v; }
IN uint8_t checked_copy(const char *p, size_t n) { char b[14] = {0}; __builtin___memcpy_chk(b + 1, p, n > 13 ? 13 : n, __builtin_object_size(b + 1, 0)); return b[1] + b[13]; }
IN void out_params(int *restrict a, double *b, void **c) { *a = 4; *b += *a; *c = b; }
IN size_t as_number(const void *p, int n) { return (size_t)((const char *)p + n) - (size_t)p; }
IN float matrix(const float m[4][4], int i) { return m[i & 3][1] + m[2][i & 3]; }
IN uint8_t letter(int i) { return "hello"[i & 3] + sizeof(char); }

/* ---- Statements ---- */
IN int sum_to(int n) { int s = 0; for (int i = 0; i < (n & 63); i++) s += i; return s; }
IN int early(int n) { for (int i = 0;; ++i) { if (i > (n & 15)) return i * 10; if (i == 7) break; } return -1; }
IN int skip(const uint8_t *p) { int s = 0, i = 0; while (i < 20) { i++; if (p[i] & 1) continue; if (p[i] > 250) break; s += p[i]; } return s; }
IN unsigned digits(unsigned v) { unsigned n = 0; do { n++; v /= 10; } while (v); return n; }
IN int nested_loops(int n) { int s = 0; for (int i = 0; i < (n & 7); i++) for (int k = i, j = 0; k-- > 0; j += 2) { if (j == 6) break; s += i * j + k; } return s; }
IN int choose(int v) { switch (v & 7) { case 0: return 10; case 1: case 2: v += 100; break; case 3: v = 5; default: v++; break; case -1: v = 0; } return v; }
IN int falls(int v) { int r = 0; switch (v) { case 1: r += 1; case 2: r += 2; case 3: { r += 4; } } return r; }
IN int switch_in_loop(int n) { int s = 0; for (int i = 0; i < 9; i++) { switch (i + (n & 3)) { case 2: continue; case 5: s += 50; break; default: s++; } s += 2; } return s; }
IN int typed(int64_t v) { switch (v) { case 0x100000000: return 1; case -3: return 2; } return 0; }
IN int dangling(int a, int b) { if (a) if (b) return 1; else return 2; return 3; }
IN int after_return(int a) { return a; a++; for (;;) a++; }
IN int block_value(int a) { int x = ({ int y = a * 2; y += 1; y; }); return x + ({ a; }); }
IN int commas(int a, int b) { int c = (a++, b += a, b * 2); return a + b + c; }
IN int chain(int a) { int b, c; b = c = a + 1; b *= c -= 3; return b ^ c; }
IN int16_t small_assign(int16_t a, uint8_t b) { a += b; a <<= 1; b *= a; a /= 3; a ^= b; a |= 1; a &= 0xfff; a %= 100; return a-- + ++b; }
IN double float_steps(double a, float b, int c) { c &= 0xffffff; a++; b -= 0.5; c += 2.7; c *= 1.5f; a /= c; --b; return a + b + c; }
IN int shadow(int a) { int r = a; { int a = 3; r += a; { long a = 4; r += a; } } for (int a = 0; a < 2; a++) r++; return r + a; }
IN float maximum(float a, float b) { return a > b ? a : b; }
IN int with_enum(int a) { enum { One = 1, Two, Five = 5, Six }; enum Kind : uint8_t { Low, High = 200 }; enum Kind k = a & 1 ? High : Low; return k + Two + Six; }
IN int assumes(int a) { if (__builtin_expect(a == 3, 0)) return 1; _Static_assert(sizeof(int) == 4, "int"); return __builtin_constant_p(a) + __builtin_constant_p(4) * 2; }
IN void nothing(void) {}
IN void only_return(int *p) { if (*p) return; *p = 6; }
IN int types(int a) { typedef struct { int v; } Local; Local l = {a}; __typeof__(a) b = l.v; __auto_type c = b; const int d = c; return d; }
IN int fib(int n) { n &= 15; return n < 2 ? n : fib(n - 1) + fib(n - 2); }
IN int uses_static(int a) { static const int k = 40 + 2; return a + k; }

/* ---- Objects ---- */
id make_object(void);
id same_object(id x);
int use_object(id x);
#define BOTH(NAME, ...) \
    IN id obj_##NAME(id a, id b, int c) { typedef id T; __VA_ARGS__ } \
    IN void *ptr_##NAME(void *a, void *b, int c) { typedef void *T; __VA_ARGS__ }
BOTH(first, return a;)
BOTH(choose, return c > 0 ? a : b;)
BOTH(local, T x = a; if (c > 1) x = b; T y = x; x = 0; return y;)
BOTH(params, if (c) { a = b; b = 0; } return a;)
BOTH(nil, if (!a) return b; if (c < 0) return 0; return a;)
BOTH(early, T x = b; if (c == 2) return x; x = a; { T z = x; if (c == 3) return z; } return x;)
BOTH(loop, T x = a; for (int i = 0; i < c; i++) { T y = x; x = i & 1 ? a : b; if (y == b && i > 2) break; } return x;)
BOTH(swap, for (int i = 0; i < c; i++) { T t = a; a = b; b = t; } return a;)
BOTH(self_assign, a = a; b = a; a = b; return a == b ? b : 0;)
IN id obj_made(id a, int c) { id x = make_object(); if (c > 2) x = a; return c == 1 ? same_object(x) : x; }
IN int obj_used(id a, id b) { return use_object(a) + use_object(same_object(b)) * 2 + use_object(make_object()) * 4; }
IN id obj_many(id a, int c) { id x = a; for (int i = 0; i < c; i++) x = i & 1 ? same_object(x) : make_object(); return x; }
IN void *obj_bridge(id a) { return (__bridge void *)a; }
typedef const struct __Thing *ThingRef;
ThingRef cf_create(void);
ThingRef cf_same(ThingRef x);
int cf_use(ThingRef x);
IN ThingRef cf_passes(ThingRef a, int c) { ThingRef x = c ? a : 0; a = 0; return x; }
IN int cf_uses(ThingRef a) { return cf_use(a) + cf_use(cf_same(a)); }
IN ThingRef cf_gives_create(void) { ThingRef x = cf_create(); return x; }
IN id obj_transfer(void) { return (__bridge_transfer id)cf_create(); }

/* ---- Bit-fields: narrow ones count as int, whatever their type says ---- */
typedef struct Narrow { unsigned a : 3; unsigned b : 31; unsigned c : 32; uint64_t d : 20; uint64_t e : 40; uint8_t f : 4; _Bool g : 1; int h : 7; uint64_t i : 32; } Narrow;
IN int64_t bits_below_zero(Narrow s) { return (s.a - 8) + (int64_t)(s.b - 0x7fffffff) + (s.f - 16) + (s.g - 2) + (s.h - 64); }
IN int64_t bits_wide(Narrow s) { return (int64_t)(s.c - 1) + (int64_t)(s.d - 0xfffff) + (int64_t)(s.i + 1) + (int64_t)(s.e - 1); }
IN int bits_compare(Narrow s) { return (s.a > -1) | (s.c > -1) << 1 | (s.a - 8 < 0) << 2 | (-s.a <= 0) << 3 | (s.d > -1) << 4 | (s.i > -1) << 5; }
IN int64_t bits_unary(Narrow s) { return (~s.a >> 1) + (int64_t)(-s.b) + (~s.c >> 1) + (~s.d >> 3) + !s.a; }
IN int64_t bits_choice(Narrow s, int c) { return (c ? s.a : 0) - 8 + (int64_t)((s.a << 29) >> 29); }
IN int64_t bits_assigned(Narrow s) { int64_t r = (s.a = 5) - 6; r += ++s.a - 9; r += s.a++ - 9; r += (s.a -= 1) - 9; r += (s.a, s.a) - 9; return r; }
IN Narrow bits_operators(Narrow s, int v) { s.a /= -2; s.b >>= 1; s.h = v; s.h *= 3; s.f += v; s.g = v & 4; s.d ^= v; s.c -= v; s.a |= s.g; return s; }
IN double bits_as_float(Narrow s) { return (s.a - 8) * 0.5 + s.h + (float)s.c; }
IN size_t bits_sizes(Narrow s) { return sizeof(+s.a) + sizeof(+s.d) * 10 + sizeof(+s.i) * 1000 + sizeof(s.a + 0u) * 10000; }
struct Gap { char a; int : 0; char b; };
struct Skip { char a; int : 5; char b; };
struct Cross { char a; short b : 12; int c : 20; char d; long long e : 33; char f; };
struct OnlyGap { char a; int : 0; };
union BitUnion { int a : 3; unsigned long long b : 41; char c; };
IN size_t bits_layouts(void) { return sizeof(struct Gap) + _Alignof(struct Gap) * 16 + __builtin_offsetof(struct Gap, b) * 256 + sizeof(struct Skip) * 4096 + _Alignof(struct Skip) * 65536 + sizeof(struct OnlyGap) * 1048576; }
IN size_t bits_layouts2(void) { return sizeof(struct Cross) + __builtin_offsetof(struct Cross, d) * 256 + __builtin_offsetof(struct Cross, f) * 65536 + sizeof(union BitUnion) * 16777216; }

/* ---- Sizes and alignment ---- */
IN size_t string_sizes(void) { return sizeof "abc" + sizeof("ab" "cde") * 16 + sizeof(char[7]) * 256 + sizeof("" ) * 4096 + sizeof(&"abc"[0]) * 65536; }
IN char string_parts(int i) { const char *s = "x\0y\x41\101" "z"; return s[i & 7 % 6] + "ab"[1] + *"q"; }
IN int name_table(int i) { const char *names[] = {"a", "bc", "def"}; return names[i & 1][0] + sizeof names / sizeof names[0] + names[2][2]; }
typedef struct Lone { double x; } Lone;
typedef struct Three { double x, y, z; } Three;
typedef Lone Lone16 __attribute__((aligned(16)));
typedef Three Three16 __attribute__((aligned(16)));
IN double over_aligned(double a) { Lone16 o = {a}; Three16 t = {a, a + 1, a + 2}; double k[2] = {7, 8}; t.z += o.x + k[0]; return t.x + t.y + t.z + k[1] + (((size_t)&t | (size_t)&o) & 15); }
typedef int Int16 __attribute__((aligned(16)));
typedef struct HoldsAligned { char c; Int16 v; char d; } HoldsAligned;
IN size_t aligned_field(HoldsAligned h) { return sizeof h + _Alignof(HoldsAligned) * 256 + __builtin_offsetof(HoldsAligned, v) * 65536 + (h.v & 1); }
typedef struct Inner { char a; double b; } Inner;
typedef struct __attribute__((packed)) HoldsPacked { char c; Inner i; short s; struct { int x; } __attribute__((aligned(8))) n; } HoldsPacked;
IN size_t packed_sizes(void) { return sizeof(HoldsPacked) + __builtin_offsetof(HoldsPacked, i.b) * 256 + __builtin_offsetof(HoldsPacked, n.x) * 65536; }
IN HoldsPacked packed_values(char a, double b) { HoldsPacked p = {a, {a, b}, 3, {4}}; p.i.b += p.n.x; return p; }
typedef struct Flexible { int n; char rest[]; } Flexible;
IN int flexible(Flexible *f) { return f->rest[f->n & 7] + sizeof *f; }

/* ---- Order ---- */
IN int tick(int *p) { return *p = *p * 3 + 1; }
IN double tickd(int *p) { return (*p = *p * 3 + 1) & 255; }
IN Point tick_point(int *p) { double d = tickd(p); return point(d, d + 1); }
IN int three(int a, int b, int c) { return a * 100 + b * 10 + c; }
IN int order_calls(int *p) { return three(tick(p), tick(p), tick(p)) - tick(p) * 2 + (tick(p) < tick(p)); }
IN void order_store(int *p, int *q) { q[tick(p) & 15] = tick(p); q[tick(p) & 15] += tick(p); q[tick(p) & 15]++; }
IN void order_structs(int *p, Point *q) { q[tick(p) & 7] = tick_point(p); q[tick(p) & 7].x = tickd(p); }
IN double order_fused(int *p) { double r = tickd(p) * tickd(p) + tickd(p); r += tickd(p) - tickd(p) * tickd(p); return r - (tickd(p) * tickd(p) - tickd(p) * tickd(p)); }
IN Point order_fields(int *p) { return (Point){.y = tickd(p), .x = tickd(p)}; }
IN int order_choice(int *p, int c) { return (tick(p) & 1 ? tick(p) : -tick(p)) + (c && tick(p) & 2 || tick(p) & 4) + (tick(p), c); }
IN int no_evaluation(int a) { int b = a; size_t s = sizeof(b++) + sizeof(__typeof__(b++)); b += __builtin_constant_p(b++); return b + s; }

/* ---- Values of assignments ---- */
IN int assign_narrow(int v) { int x; uint8_t y; x = y = v; int8_t z; x += z = v; _Bool b; x += b = v & 6; return x; }
IN double assign_float(double v) { float f; double d = f = v; int i; d += i = 2.75; return d + (f += 0.1); }
IN int assign_ops(uint8_t v) { int r = (v += 100); r += v++ * 3; r += ++v; r += (v <<= 1); r -= (v = ~v); r += (v >>= 1); return r + v--; }
IN int assign_bool(int a) { _Bool b = a & 1; int r = b++; r += b; r = r * 2 + b--; r = r * 2 + b; b += 7; r = r * 2 + b; b *= 0; b |= a & 2; return r * 2 + b; }
IN uint16_t assign_shift(uint16_t v, int n) { v <<= n & 15; v ^= v >> 3; v = -v; v %= 1000; return v; }

/* ---- Constants ---- */
enum Signed { Below = -1, Top = 0x7fffffff };
enum Unsigned { Zero, High32 = 0x80000000 };
enum Long { Forty = 1ll << 40, After };
IN int enum_types(int a) { enum Unsigned u = a; enum Signed s = a; return (u - 1 > 0) + (s - 1 > 0) * 2 + sizeof(enum Long) * 4 + sizeof(Zero) * 100 + sizeof(Forty) * 1000 + (After - Forty == 1) * 10000; }
/* Behind the largest number of a type stands one of a larger type, and no constant is an int if one cannot be. */
enum { OverInt = 0x7fffffff, PastInt, PastPast };
enum { OverUnsigned = 0xffffffff, PastUnsigned };
enum { NearUnsigned = 0xfffffffe, LastUnsigned };
enum { LittleOne = 1, LittleBig = 0x80000000 };
enum { LittleTwo = 1, LittleHuge = 0x100000000 };
enum { MinusSmall = -1, MinusBig = 0x80000000 };
enum { UnsignedFive = 5u, BelowFive = UnsignedFive - 6, LongFive = 5l, SizeInside = sizeof(LongFive) };
enum { LongInside = 0x100000000, SizeOfLong = sizeof(LongInside), BackToSmall = LongInside - 0xffffffff, SizeOfBack = sizeof(BackToSmall) };
enum { Lowest = -2147483649, LowestNext, SizeOfNext = sizeof(LowestNext) };
IN int64_t past_ends(void) { return (int64_t)PastInt + (int64_t)PastPast * 3 + (int64_t)PastUnsigned * 5 + (int64_t)LastUnsigned * 7 + (int64_t)LowestNext * 11; }
IN int signs_of_constants(int a) { return (LittleOne - 2 < 0) | (LittleTwo - 2 < 0) << 1 | (MinusSmall < 0u) << 2 | (BelowFive < 0) << 3 | (LittleOne - 2 < a) << 4 | (NearUnsigned > -1) << 5; }
IN size_t sizes_of_constants(void) { return sizeof(LittleOne) + sizeof(LittleTwo) * 10 + sizeof(MinusSmall) * 100 + sizeof(OverInt) * 1000 + sizeof(OverUnsigned) * 10000 + sizeof(UnsignedFive) * 100000; }
IN size_t sizes_inside(void) { return SizeInside + SizeOfLong * 10 + SizeOfBack * 100 + SizeOfNext * 1000 + BackToSmall * 10000; }
IN int64_t past_ends_inside(int a) { enum { Here = 0x7fffffff, Next }; enum { Low, High = 0xfffffffe, Higher, Highest }; return Next + a + Highest * 2 + (Low - 1 < 0); }
IN int bad_past_long(void) { enum { Last = 0x7fffffffffffffff, None }; return None > 0; }
IN int folds(void) { return (0xFFFFFFFF > -1) | (-1 < 0u) << 1 | (~0u >> 31 == 1) << 2 | ((unsigned char)-1 >> 4 == 15) << 3 | (-7 / 2 == -3) << 4 | (-7 % 3 == -1) << 5 | (0.1f == 0.1) << 6 | !0.0 << 7 | ((char)300 == 44) << 8 | ('\377' < 0) << 9 | (-2147483648 < 0) << 10 | (0x80000000 > 0) << 11 | ((_Bool)0.1 == 1) << 12 | (5 / 2.0 > 2) << 13 | (-1l < 1u) << 14 | ((1 ? -1 : 1u) > 0) << 15; }
IN size_t fold_sizes(void) { return sizeof(1 ? 'a' : 1l) + sizeof(1 ? (char)1 : (char)2) * 10 + sizeof('a') * 100 + sizeof(1.0f * 2) * 1000 + sizeof(1.0f + 2.0) * 10000 + sizeof((short)1 + (char)1) * 100000 + sizeof(!1.0) * 1000000; }
IN double fold_numbers(double a) { return (int)3.99 + (int)-3.99 * 10 + 0x10 % 7 + (1 << 10) + a * (1.0 / 3) + 1e308 * 10 * 0 + -0.0; }
IN int64_t mixed_choice(int c, int8_t s, uint8_t u) { return (c ? -1 : 1u) + (int64_t)(c > 3 ? s : u) + (c & 1 ? s : 2.5f) + (c & 2 ? 0 : -1ll); }
IN int promotions(uint8_t a, int8_t b, uint16_t c) { return (~a >> 1) + (b >> 1) + ((uint8_t)~a >> 1) + ~c + -a + (a - 256 < 0) + ((uint8_t)(a + 1) == 0); }
IN int remainders(int a, int b, uint8_t c) { b |= 1; if (b == -1) b = 3; return a / b * 7 + a % b + -a / (c + 1) + (unsigned)a % 10u; }

/* ---- Products, again ---- */
IN double fuse_plus(double a, double b, double c) { return +(a * b) + c; }
IN double fuse_twice_minus(double a, double b, double c) { return - -(a * b) + c; }
IN double fuse_chain(double a, double b, double c, double d) { return a * b * c + d - a * d; }
IN double fuse_choice(double a, double b, double c, int k) { return (k & 1 ? a * b : a) + c; }
IN double fuse_statement(double a, double b, double c) { return ({ a * b; }) + c; }
IN double fuse_same_cast(double a, double b, double c) { return (double)(a * b) + c; }
IN double fuse_cast_float(float a, float b, double c) { return (double)(a * b) + c; }
IN double fuse_value(double a, double b, double c) { double y; return (y = a * b) + c + y; }
IN double fuse_negated_assign(double a, double b, double c) { c += -(a * b); c -= -(b * b); c -= a * b * 3; return c; }
IN float fuse_mixed_assign(float a, float b, double c, float d) { d += a * c; a -= b * d; return a + d; }
IN double fuse_sum_of_sums(double a, double b, double c) { return (a + b * c) * (a - b * c) - (a * a - c * c); }
IN float fuse_ints(int a, float b, int c) { return a * b + c * c + a * 2; }

/* ---- Structs, again ---- */
IN double of_values(Point a, Point b, int c) { return (c ? a : b).x + add(a, b).y + (a = b).x + (b, a).y + mix(3).m[1] + big(c).v[1]; }
IN Point turned(Point a) { a = (Point){a.y, a.x}; a = a; Point t[2] = {a, {a.y, 1}}; a = t[1]; t[0].x += a.x; return t[0]; }
IN int matrices(int i) { int m[2][3] = {{1}, {2, 3}}, n[2][3] = {1, 2, 3, 4}, k[] = {[3] = i, 5, [1] = 2}; return m[i & 1][i & 1] + n[1][0] + n[i & 1][1] * 2 + k[4] + k[1] + k[3] + sizeof k; }
IN Rect named_parts(double a) { Rect r = {.origin.x = a, .origin.y = a + 1, .size = {.w = 1}, .size.h = 9}; return r; }
IN Mix named_twice(float a) { return (Mix){.a = a, .b = 2, .c = 3, .d = 4, .b = a + 1}; }
IN double literal_places(double a, int i) { Point *p = &(Point){a, 2}; Point *q = (Point[]){{a, 3}, {4, a}}; p->x += q[i & 1].x; return p->x + p->y + q[1].y + (int[3]){1, 2, i}[2]; }
IN Point summed(const Point *p, int n) { Point s = {0}; for (int i = 0; i < (n & 15); i++) s = add(s, p[i]); return s; }
IN int large_zero(int i) { char b[5000] = {1, 2}; b[i & 4095] += 3; int s = 0; for (int k = 0; k < 5000; k += 61) s += b[k] * (k + 1); s += b[1] + b[4999] + b[i & 4095]; return s; }
IN int large_zero_ints(int i) { struct { int64_t v[300]; char c; } b = {.c = i}; for (int k = 0; k < 300; k += 13) i += b.v[k]; return i + b.c; }
IN Big big_through(Big *b, int i) { Big c = *b; c.v[i & 15]++; *b = c; Big d; d = c; return d; }
typedef struct Node { struct Node *next; int v; } Node;
IN int list(int a) { Node x = {0, a}, y = {&x, a + 1}, z = {.next = &y}; int s = 0; for (const Node *n = &z; n; n = n->next) s = s * 3 + n->v; return s + z.next->next->v; }

/* ---- Pointers, again ---- */
IN int64_t pointer_steps(const int32_t *p, uint8_t a, int8_t b) { p += 40; const int32_t *q = p - (a & 7) + (b & 3); q -= 2; q++; --q; return q[-1] + *(q + 2) + (q - p) * 1000 + (q < p) * 7 + (&p[2] == p + 2) + (int8_t)-1[p]; }
IN int pointer_kinds(void *p, const Three *t) { const Three *u = t + 3; void **v = &p; return (int)(u - t) + (p != 0) * 10 + (*v == p) * 100 + ((char *)p + 1 > (char *)p) * 1000 + (tick != 0) * 10000 + !p; }
IN uint8_t *move_back(uint8_t *p, uint8_t n) { uint8_t *e = p + 200; while (n--) *--e = n; return e; }

/* ---- Statements, again ---- */
IN int dead_values(int a) { int r = a & 1 ? ({ return 5; 1; }) : 2; return r + (a & 2 || ({ return r; 0; })); }
IN int dead_code(int a) { if (0) { a = 9; while (a) a--; } if (1) a++; else a = 3; while (0) a = 1; do a++; while (0); for (;;) { if (a) break; else { return 4; a = 2; } a = 1; } return a; a = 1; { int b = a; switch (b) { case 1: a++; } } return a; }
IN int switches(int a, uint8_t b) { int r = 0; switch (a & 3) { int unused; default: r = 1; case 0: switch (b) { case 0: r += 10; break; case 255: return r; default: r += 20; } r++; break; case 2: { r = 7; break; } case 3:; } return r; }
IN int switch_types(int8_t a, uint64_t b, uint32_t c) { int r = 0; switch (a) { case -1: r = 1; break; case 'a': r = 2; } switch (b) { case -1: r += 10; break; case 3: r += 20; } switch (c) { case -1: r += 100; break; case 0x80000000: r += 200; break; case 2: r += 300; } return r; }
IN int switch_loops(int a) { int s = 0, i = 0; do { switch (i++ & 3) { case 0: continue; case 1: for (int k = 0; k < 3; k++) { if (k == 1) break; s += k + 1; } break; case 2: while (1) { s += 5; if (s > (a & 63)) break; } default: s++; } s *= 2; } while (i < 9); return s; }
IN int do_continue(int a) { int n = 0; do { if (n & 1) continue; a += n; } while (++n < 10 && a < 100); return a * 10 + n; }
IN int nested_choice(int a) { return a < 0 ? a < -5 ? 1 : 2 : a > 5 ? a > 10 ? 3 : 4 : 5; }
IN int conditions(int a, double d, const char *p) { int r = 0; if (a) r |= 1; if (d) r |= 2; if (!p) r |= 4; if (!(a && d) || p == 0) r |= 8; while (a & 4 && r < 100) r += 30; for (; !(r & 1) && r < 50;) r += 7; return r; }
IN int falling(int a) { int r = 0; switch (a & 3) { case 0: r = 1; __attribute__((fallthrough)); case 1: r += 2; break; default: r = 9; } return r; }
IN int case_in_if(int a) { switch (a & 3) { case 1: if (a & 4) { case 2: a = 4; } else a++; } return a; }
IN int case_behind_break(int a) { int r = 0; switch (a & 3) { case 1: r = 1; break; if (a) { case 2: r = 20; } else r = 3; r += 5; break; default: r = 9; } return r; }
IN int case_in_while(int a, int n) { int r = 0; n &= 7; switch (a & 3) { while (n > 0) { case 0: r += 1; case 1: r += 10; n--; } } return r; }
IN int case_in_for(int a, int n) { int r = 0, i = 5; n &= 7; switch (a & 3) { for (i = 1; i < n; i++, r += 100) { r += 7; case 2: r += i; if (r > 50) continue; default: r += 3; } case 3: r--; } return r; }
IN int case_in_do(int a) { switch (a & 3) { case 0: return 5; do { case 3: return 7; } while (0); } return -1; }
IN int duff(int a, int n) { int r = a; n = (n & 31) + 1; int c = (n + 3) / 4; switch (n % 4) { case 0: do { r += 1; case 3: r *= 3; case 2: r ^= 5; case 1: r += 7; } while (--c > 0); } return r; }
IN int case_and_inner_switch(int a, int b) { int r = 0; switch (a & 3) { while (r < 9) { switch (b & 1) { case 0: r += 2; break; case 1: r += 3; } case 1: r++; } default: r += 40; } return r; }
IN int unused_values(int a) { a; a + 1; (void)a; (void)(a = 3, 4); &a; "x"; ; ({ ; }); return a; }

/* ---- Calls and conversions around them ---- */
IN double takes(float a, int8_t b, _Bool c, uint16_t d, double e) { a += b; b++; d -= 1; return a + b * 2 + c * 4 + d + e; }
IN int8_t gives_small(int a) { return a; }
IN _Bool gives_bool(double a) { return a; }
IN uint32_t gives_unsigned(int8_t a) { return a; }
IN double call_conversions(int a, double b) { return takes(a, a, b, a, a) + takes(b > 1e9 || b < -1e9 || b != b ? 1 : b, 300, a & 4, 70000, 'a') + gives_small(a) + gives_bool(b) + (int64_t)gives_unsigned(a); }
IN int call_forms(int a) { return (*gives_small)(a) + (&gives_small)(a + 1) + (gives_small)(a + 2) + (**gives_small)(a + 3); }
IN int is_even(unsigned n);
IN int is_odd(unsigned n) { return n ? is_even(n - 1) : 0; }
IN int is_even(unsigned n) { return n ? is_odd(n - 1) : 1; }
IN int mutual(unsigned n) { return is_even(n & 31) * 2 + is_odd(n & 15); }
IN void add_to(int *p, int n) { *p += n; }
IN int void_choice(int a) { int r = a; a & 1 ? add_to(&r, 5) : add_to(&r, 7); a & 2 ? (void)(r = 1) : (void)0; (add_to(&r, 1), add_to(&r, 2)); return r; }
IN float third_of(const float m[16], const float (*rows)[4], int i) { return m[(i & 3) * 4 + 1] * rows[i & 1][2] + (*rows)[1] + sizeof(m) + sizeof(*rows); }

/* ---- Names ---- */
enum { FirstOf = 3, SecondOf = FirstOf * 2 + 1, ThirdOf, NegativeOf = -SecondOf };
enum Small : uint8_t { SmallMost = 255, SmallNone = 0 };
enum Wide : int64_t { WideMost = 0x7fffffffffffffff, WideOne = 1 };
typedef const int ConstInt;
typedef struct { enum Small s; enum Wide w; enum Unsigned u; enum Signed n; } Enums;
IN int64_t enum_values(Enums e, int a) { enum Small s = a; e.u -= 1; return FirstOf + SecondOf * ThirdOf + NegativeOf + (s == SmallMost) + s + (e.w < WideOne) + (e.n < 0) * 2 + (e.u > 5) * 4 + sizeof e + (enum Small)(a + 1) + (SmallMost + 1); }
IN int shadowed_types(int Point) { typedef int Rect; Rect r = Point; { double Rect = 2.5; r += Rect * 2; } struct Bits { int a; } b = {r}; struct Bits *p = &b; p->a++; ConstInt k = b.a; return k + sizeof(struct Bits) + sizeof(Rect); }
IN int near(int Mix, int four) { int id = Mix, sizes = four; for (int four = 0; four < 3; four++) id += four; return id + sizes; }
IN int inner_tags(int a) { struct T { char c; } x = {a}; { struct T { int v[3]; } y = {{a, 2}}; a = y.v[1] + sizeof y; } return a + x.c + sizeof(struct T); }

/* ---- Places ---- */
IN int odd_places(int a, int *p) { int x; (x) = a; *&x += 1; *&p[1] = x; (&p[2])[-1]++; 2[p] = p[1]; int *q = &*p; int **r = &q; **r = x; *(*r)++ ^= 3; ++*q; return x + p[0] + (q - p); }
IN int copy_text(char *d, const char *s) { char *e = d; int n = 40; while (--n && (*d++ = *s++)) ; do *d++ = n; while (--n > 30); return d - e; }
IN int if_assigns(int a, int b) { int c; if ((c = a & b)) return c; else if (!(c = a | b)) return -1; return c ^ a; }
IN Rect inner_places(Rect r, const Rect *p, int c) { r.origin = p->origin; r.size.w = (&r.origin)->x; Point *o = c & 1 ? &r.origin : 0; if (o) o->y = p[1].size.h; return c & 2 ? *p : r; }
typedef struct Table { Point rows[3]; uint8_t tags[3]; const char *name; int (*call)(int); } Table;
IN double tables(Table t, const Table *p, int i) { Table u = *p; u.rows[1] = t.rows[2]; u.tags[i % 3 & 1] = t.tags[1] + 200; t = u; return t.rows[1].x + t.tags[0] + t.tags[1] + (p->call == 0) + (t.call != u.call) + (&t.rows[2] - t.rows); }
IN Table made_table(double a, int i) { Table t = {{{a}, {.y = a}}, {1, 2, 3}, 0}; t.rows[i & 1].x += 1; return t; }
IN double made_values(double a, int i) { return made_table(a, i).rows[1].y + made_table(a, i).tags[i & 1] + (made_table(a, 1).name == 0); }
IN uint32_t union_bits(float a) { union { float f; uint32_t u; struct { uint16_t lo, hi; } h; uint8_t b[4]; } v = {a}; v.h.lo ^= 0xff; v.b[3] &= 0x7f; return v.u; }
union Loose { uint8_t a; uint32_t b[4]; };
IN uint32_t union_rest(int x) { union Loose none = {0}, one = {.a = x}; uint32_t r = 0; for (int i = 0; i < 4; i++) r = r * 3 + (none.b[i] | one.b[i]); return r; }
IN int64_t casts(int8_t a, uint32_t b, double d) { return (uint32_t)a + (int64_t)(uint8_t)a + (int32_t)b + (int16_t)b + (uint8_t)(int)(d > -1e6 && d < 1e6 ? d : 0) + (long)(char)b + -(_Bool)a + ~(_Bool)b; }
IN long double long_doubles(long double a, float b) { long double c = a * 2.0L; c += b; return c > 1 ? c : -c; }
IN int copies(uint8_t *p, int n) { uint8_t t[64]; __builtin_memcpy(t, p, n & 63); __builtin_memmove(p + 3, p, n & 31); Point a = {1, 2}, b; __builtin_memcpy(&b, &a, sizeof b); return (n & 63 ? t[(n & 63) - 1] : 0) + b.y; }

/* ---- Objects, again ---- */
IN id obj_choice(id a, int c) { id x = c ? make_object() : a; if (!x) return a; return c > 2 ? same_object(x) : x; }
IN id obj_chain(id a, id b, int c) { id x, y; x = y = c ? a : b; a = 0; b = 0; return c > 1 ? y : x; }
IN id obj_leaves(id a, int c) { for (int i = 0; i < 5; i++) { id t = make_object(); if (i == c) return t; if (i == 3) { id u = t; a = u; continue; } if (c == 4 && i == 2) break; } return a; }
IN int obj_condition(id a) { id x; int r = 0; if ((x = make_object())) r = 1; while ((x = same_object(x)) && r < 5) r++; (void)x; return r + (x == a) + (a != 0 && x) * 2; }
IN id obj_shadow(id a) { id x = make_object(); { id x = a; a = x; } return x == a ? 0 : x; }
int eats_object(__attribute__((ns_consumed)) id x);
IN int obj_eats(__attribute__((ns_consumed)) id a, __attribute__((ns_consumed)) id b, int c) { if (c) a = b; id x = a; a = 0; return x == b; }
IN int obj_feeds(id a, int c) { int r = eats_object(a) + eats_object(make_object()); id x = a; if (c > 1) r += eats_object(x); return r + (x == a); }
IN id obj_makes(id a, id b, int c) __attribute__((ns_returns_retained)) { id x = c > 1 ? a : b; return c > 3 ? make_object() : x; }
IN id obj_unretained(id a) { __unsafe_unretained id x = a; return x; }

/* ---- Vectors ---- */
typedef float Float2 __attribute__((ext_vector_type(2)));
typedef float Float3 __attribute__((__ext_vector_type__(3)));
typedef __attribute__((__ext_vector_type__(4))) float Float4;
typedef __attribute__((__ext_vector_type__(4), __aligned__(4))) float PackedFour;
typedef double DThree __attribute__((ext_vector_type(3)));
typedef double DFour __attribute__((ext_vector_type(4)));
typedef int IFour __attribute__((ext_vector_type(4)));
typedef unsigned UThree __attribute__((ext_vector_type(3)));
typedef signed char Bytes __attribute__((ext_vector_type(8)));
typedef unsigned short Shorts __attribute__((ext_vector_type(4)));
typedef __attribute__((neon_vector_type(2))) float NTwo;
typedef __attribute__((neon_vector_type(8))) int8_t NBytes;
typedef struct { Float4 vector; } Quat;
typedef struct { Float3 columns[3]; } Mat;
typedef struct { Float2 columns[2]; } SmallMat;
typedef struct { char tag; Float3 at; float w; } Tagged;

IN float lane_x(Float4 a) { return a.x; }
IN float lane_of_part(Float4 *p) { return p->xy.x; }
IN Float3 part(Float4 a) { return a.zxy; }
IN Float4 parts(Float4 a, Float2 b) { a.yw = b; a.s2 = b.x; a.lo.y += b.y; return a.wzyx; }
IN Float2 halves(Float4 a) { return a.lo * a.hi - a.even + a.odd; }
IN Float3 cross(Float3 x, Float3 y) { return (x.zxy * y - x * y.zxy).zxy; }
IN float vector_dot(Float3 x, Float3 y) { Float3 p = x * y; return p.x + p.y + p.z; }
IN Float3 fuse_vectors(Float3 a, Float3 b, Float3 c) { return a * b + c; }
IN Float3 fuse_vectors_right(Float3 a, Float3 b, Float3 c) { return c - a * b; }
IN Float3 fuse_vectors_minus(Float3 a, Float3 b, float c) { return -(a * b) - c * a; }
IN DThree fuse_doubles(DThree a, double b, DThree c) { c += a * b; c -= c * a; return c; }
IN Float3 no_fuse_vectors(Float3 a, Float3 b, Float3 c) { Float3 p = a * b; return p + c; }
#pragma STDC FP_CONTRACT OFF
IN Float3 apart_vectors(Float3 a, Float3 b, Float3 c) { return a * b + c - b * c; }
#pragma STDC FP_CONTRACT ON
IN Float4 divided(Float4 a, float b, double c) { return a / b + 1 / a - c; }
IN Float4 compared(Float4 a, Float4 b) { return (Float4)((a < b) & (IFour)b); }
IN IFour compared_ints(IFour a, IFour b, UThree c, UThree d) { UThree m = (UThree)(c >= d); return (a == b) | (a > 3) ^ (IFour){m.x, m.y, m.z}; }
IN IFour int_lanes(IFour a, IFour b) { return ~a * b - (a >> 3) + (b << 2) % 7 + -a; }
IN UThree unsigned_lanes(UThree a, UThree b) { return (a >> 5) ^ b / 3 | a; }
IN Bytes small_lanes(Bytes a, Bytes b) { return a * b + (a >> 1) + (Bytes)(a < b); }
IN Shorts short_lanes(Shorts a) { return a * a - (a >> 3); }
IN int promoted_lanes(Bytes a, Shorts b) { return a.s0 + a.s7 * b.x - b[3]; }
IN float indexed_lane(Float4 a, int i) { a[i & 3] += 1; return a[2] + a[i & 3] + (a * a)[i & 1]; }
IN Quat quat(float x, float r) { return (Quat){{x, 2, 3, r}}; }
IN Quat quat_of(Float4 v) { return (Quat){v}; }
IN Quat conjugate(Quat q) { return quat_of(q.vector * (Float4){-1, -1, -1, 1}); }
IN Float3 rotate_part(Quat q, Float3 v) { return conjugate(q).vector.xyz * v.x + quat(v.y, v.z).vector.yzw; }
IN Float4 turned_quat(Quat q) { return __builtin_shufflevector(q.vector, -q.vector, 3, 6, 1, 4); }
IN Float2 narrow_choice(Float4 a, Float4 b) { return __builtin_shufflevector(a, b, 7, 0); }
IN Mat matrix_of(Float3 a, Float3 b, float s) { Mat m = {.columns[0] = a, .columns[1] = b, .columns[2] = (Float3){s}}; return m; }
IN Mat scaled(float s, Mat m) { m.columns[0] *= s; m.columns[1] *= s; for (int i = 0; i < 3; ++i) m.columns[i].z -= m.columns[2 - i].x; return m; }
IN Float3 times(Mat m, Float3 v) { Float3 r = m.columns[0] * v[0]; r += m.columns[1] * v[1]; r = m.columns[2] * v[2] + r; return r; }
IN float trace(const Mat *m) { const Float3 *c = m->columns; return c[0][0] + c[1][1] + c[2][2]; }
IN float determinant(SmallMat m) { return m.columns[0][0] * m.columns[1][1] - m.columns[0][1] * m.columns[1][0]; }
IN Float4 load_packed(const float *p) { return *(const PackedFour *)(p + 1); }
IN void store_packed(float *p, Float4 v) { *(PackedFour *)(p + 1) = v; ((PackedFour *)p)->xy = v.zw; }
IN Tagged tagged(Float3 a, float w) { Tagged t = {1, a, w}; t.at.y = w; return t; }
IN Float3 choose_vector(int c, Float3 a, Float3 b) { return c > 0 ? a : c < -3 ? 0.5f : a + b; }
IN Float3 zero_three(void) { Float3 z = 0; Float3 y = {0}; Float3 x = {1, 2}; return z + y - x; }
IN DFour doubles(DFour a, DThree b) { a.xyz = b; a.w = -a.w; return a * 2 + a.wzyx; }
IN IFour converted(float a) { return (IFour)3 + (int)a; }
IN int64_t bits_of_two(Float2 a) { return __builtin_bit_cast(int64_t, a) ^ __builtin_bit_cast(int, a.x); }
IN Float2 two_of_bits(int64_t a) { return (Float2)__builtin_bit_cast(NTwo, (NBytes)__builtin_bit_cast(NBytes, a)); }
IN Float4 swap_lanes(Float4 a) { Float4 b = a; b = b.wzyx; b.xy = b.yx; return b; }
IN int pick_vector(float a) __attribute__((overloadable)) { return 1; }
IN int pick_vector(double a) __attribute__((overloadable)) { return 2; }
IN int pick_vector(long double a) __attribute__((overloadable)) { return 5; }
IN int pick_vector(Float2 a) __attribute__((overloadable)) { return 3; }
IN int pick_vector(Float3 a) __attribute__((overloadable)) { return 4; }
IN int pick_vector(__int128 a) __attribute__((overloadable));
IN int picks(float a, Float3 b, Float4 c) { return pick_vector(a) + pick_vector((double)a) * 10 + pick_vector((long double)a) * 10000 + pick_vector(b) * 100 + pick_vector(c.zw) * 1000; }
IN int promoted_pick(double a) __attribute__((overloadable)) { return 1; }
IN int promoted_pick(Float2 a) __attribute__((overloadable)) { return 2; }
IN int overload_by_conversion(float a, int b) { return promoted_pick(a) + promoted_pick(b) * 10; }
IN int int_pick(int a) __attribute__((overloadable)) { return a + 1; }
IN int int_pick(long a) __attribute__((overloadable)) { return (int)a + 20; }
IN int overload_int_promote(short a, long b) { return int_pick(a) + int_pick(b) * 100; }
IN Float2 splat_pick(Float2 a, Float2 b) __attribute__((overloadable)) { return a + b; }
IN Float3 splat_pick(Float3 a, Float3 b) __attribute__((overloadable)) { return a - b; }
IN Float2 overload_splat(Float2 a, float s) { return splat_pick(a, s) + splat_pick(2, a); }
IN int ptr_pick(void *p) __attribute__((overloadable)) { return p != 0 ? 7 : 3; }
IN int ptr_pick(_Bool b) __attribute__((overloadable)) { return b ? 1 : 0; }
IN int overload_ptr(int *p) { return ptr_pick(p) + ptr_pick((int *)0) * 10; }
IN int flag_pick(double a, _Bool b) __attribute__((overloadable)) { return (int)a + (b ? 10 : 0); }
IN int flag_pick(Float2 a, _Bool b) __attribute__((overloadable)) { return (int)a.x + (b ? 20 : 0); }
IN int overload_bool(double a) { return flag_pick(a, 1) + flag_pick(a, 0) * 100; }
typedef signed char Bytes4 __attribute__((ext_vector_type(4)));
IN IFour convert_vec_f2i(Float4 a) { return __builtin_convertvector(a, IFour); }
IN Bytes4 convert_vec_s2b(Shorts a) { return __builtin_convertvector(a & 255, Bytes4); }
IN DFour convert_vec_i2d(IFour a) { return __builtin_convertvector(a, DFour); }
IN double scalar_math_builtins(double a, float b, double c) {
    double x = __builtin_fabs(a) + 1.0;
    float y = __builtin_fabsf(b) + 1.0f;
    return __builtin_sqrt(x) + __builtin_sqrtf(y) + __builtin_ceil(a) + __builtin_floor(a) + __builtin_trunc(a) +
           __builtin_round(a) + __builtin_copysign(a, c) + __builtin_fmax(a, c) + __builtin_fmin(a, c) +
           __builtin_fma(a, (double)b, c) + (__builtin_fabsl((long double)a) != __builtin_infl());
}
IN int local_extern_decl(int a) { extern int wraps(int); return wraps(a); }
IN int local_proto_decl(int a) { int wraps(int); return wraps(a); }
IN __typeof__(((float)1 + 1.0)) typeof_lane(Float4 a) { __typeof__(a.xyz) b = a.xyz; return b.y; }
IN int nonblocking_step(int a) __attribute__((nonblocking)) { return a + 7; }
IN float vector_ptr_sum(const Float2 *p) { return p ? p->x + p->y : 0; }

/* ---- Compiler builtins: overflow, carry, bits, FP classify, strings, elementwise, reduce ---- */
IN int64_t overflow_same(int32_t a, int32_t b, uint64_t u, uint64_t v) {
    int32_t r1 = 0, r2 = 0, r3 = 0;
    uint64_t r4 = 0, r5 = 0, r6 = 0;
    int flags = __builtin_add_overflow(a, b, &r1)
              | (__builtin_sub_overflow(a, b, &r2) << 1)
              | (__builtin_mul_overflow(a, b, &r3) << 2)
              | (__builtin_add_overflow(u, v, &r4) << 3)
              | (__builtin_sub_overflow(u, v, &r5) << 4)
              | (__builtin_mul_overflow(u, v, &r6) << 5);
    return (int64_t)r1 + r2 + r3 + (int64_t)(r4 ^ r5 ^ r6) + flags * 17;
}
IN int64_t overflow_mixed(int64_t a, uint64_t b, int8_t s, uint8_t u) {
    int8_t o1 = 0; uint8_t o2 = 0; int32_t o3 = 0; uint64_t o4 = 0; _Bool ob1 = 0, ob2 = 0;
    int f = __builtin_add_overflow(a, b, &o1)
          | (__builtin_sub_overflow(a, b, &o2) << 1)
          | (__builtin_mul_overflow(a, (int64_t)s, &o3) << 2)
          | (__builtin_mul_overflow(a, -1, &o4) << 3)
          | (__builtin_add_overflow(s, u, &ob1) << 4)
          | (__builtin_mul_overflow(s, (int8_t)-1, &ob2) << 5);
    return (int64_t)o1 + o2 + o3 + (int64_t)o4 + ob1 * 3 + ob2 * 5 + f * 31;
}
IN int64_t overflow_edges(void) {
    int64_t mn = (-9223372036854775807LL - 1LL);
    uint64_t u64 = 0; int64_t s64 = 0; int8_t s8 = 0; _Bool b = 0;
    int r = __builtin_mul_overflow(mn, -1, &u64) * 1
          + __builtin_mul_overflow(mn, -1, &s64) * 2
          + __builtin_mul_overflow(mn, 1, &s64) * 4
          + __builtin_mul_overflow(mn, 0, &s8) * 8
          + __builtin_mul_overflow(-2, 64, &s8) * 16
          + __builtin_mul_overflow(-2, -64, &s8) * 32
          + __builtin_add_overflow(1, 1, &b) * 64 + b * 128;
    int s32 = 0; unsigned u32 = 0; long sl = 0; unsigned long ul = 0;
    r += __builtin_sadd_overflow(2147483647, 1, &s32) * 256
       + __builtin_uadd_overflow(4294967295u, 1u, &u32) * 512
       + __builtin_ssubl_overflow(sl, 1L, &sl) * 1024
       + __builtin_umulll_overflow(1ULL << 40, 1ULL << 40, (unsigned long long *)&ul) * 2048;
    return r + (int64_t)u64 + s64 + s8 + s32 + u32;
}
IN uint64_t carries(uint8_t a8, uint8_t b8, uint32_t a32, uint32_t b32, uint64_t a64, uint64_t b64) {
    uint8_t c8 = 0; uint32_t c32 = 0; unsigned long long c64 = 0;
    uint8_t s8 = __builtin_addcb(a8, b8, 1, &c8);
    uint8_t d8 = __builtin_subcb(a8, b8, c8, &c8);
    uint32_t s32 = __builtin_addc(a32, b32, 1u, &c32);
    uint32_t d32 = __builtin_subc(a32, b32, c32, &c32);
    uint64_t s64 = __builtin_addcll(a64, b64, 1ULL, &c64);
    uint64_t d64 = __builtin_subcll(a64, b64, c64, &c64);
    return (uint64_t)s8 + d8 + s32 + d32 + s64 + d64 + c8 + c32 + c64;
}
IN uint64_t bit_builtins(uint8_t u8, uint16_t u16, uint32_t u32, uint64_t u64, int32_t s32, int64_t s64) {
    uint64_t r = 0;
    r += (uint64_t)__builtin_clzg(u8, 77) + (uint64_t)__builtin_ctzg(u8, 88) + (uint64_t)__builtin_popcountg(u8);
    r += (uint64_t)__builtin_clzg(u16, 19) + (uint64_t)__builtin_ctzg(u16, 23) + (uint64_t)__builtin_popcountg(u16);
    if (u16) r += (uint64_t)__builtin_clzs(u16) + (uint64_t)__builtin_ctzs(u16);
    r += (uint64_t)__builtin_clzg(u64, 99) + (uint64_t)__builtin_ctzg(u64, 101) + (uint64_t)__builtin_popcountg(u64);
    r += (uint64_t)__builtin_ffs(s32) + (uint64_t)__builtin_ffsl(s64) + (uint64_t)__builtin_ffsll(s64);
    r += (uint64_t)__builtin_clrsb(s32) + (uint64_t)__builtin_clrsbl(s64) + (uint64_t)__builtin_clrsbll(s64);
    r += (uint64_t)__builtin_parity(u32) + (uint64_t)__builtin_parityl(u64) + (uint64_t)__builtin_parityll(u64);
    r ^= __builtin_bitreverse8(u8) ^ ((uint64_t)__builtin_bitreverse16(u16) << 8)
       ^ ((uint64_t)__builtin_bitreverse32(u32) << 16) ^ __builtin_bitreverse64(u64);
    r ^= __builtin_rotateleft8(u8, u32) ^ __builtin_rotateright8(u8, u32);
    r ^= __builtin_rotateleft16(u16, u32) ^ __builtin_rotateright16(u16, u32);
    r ^= __builtin_rotateleft32(u32, s32) ^ __builtin_rotateright32(u32, s32);
    r ^= __builtin_rotateleft64(u64, s32) ^ __builtin_rotateright64(u64, s32);
    r += (uint64_t)(s32 != (-2147483647 - 1) ? __builtin_abs(s32) : 0);
    r += (uint64_t)(s64 != (-9223372036854775807LL - 1LL) ? __builtin_llabs(s64) : 0);
    r += __builtin_arm_clz(u32) + __builtin_arm_clz64(u64) + __builtin_arm_cls(u32) + __builtin_arm_cls64(u64);
    r ^= __builtin_arm_rbit(u32) ^ __builtin_arm_rbit64(u64);
    r ^= __builtin_arm_crc32b(u32, u8) ^ __builtin_arm_crc32h(u32, u16) ^ __builtin_arm_crc32w(u32, u32) ^ __builtin_arm_crc32d(u32, u64);
    r ^= __builtin_arm_crc32cb(u32, u8) ^ __builtin_arm_crc32ch(u32, u16) ^ __builtin_arm_crc32cw(u32, u32) ^ __builtin_arm_crc32cd(u32, u64);
    __builtin_arm_nop();
    return r;
}
IN int fp_classify_builtins(double a, double b, float fa, float fb) {
    int r = __builtin_isnan(a) + __builtin_isinf(a) * 2 + __builtin_isfinite(a) * 4 + __builtin_isnormal(a) * 8
          + __builtin_signbit(a) * 16 + __builtin_signbitf(fa) * 32 + (__builtin_isinf_sign(a) + 2) * 64;
    r += __builtin_fpclassify(1, 2, 3, 4, 5, a) * 256 + __builtin_fpclassify(1, 2, 3, 4, 5, fa) * 2048;
    r += __builtin_isgreater(a, b) + __builtin_isgreaterequal(a, b) * 2 + __builtin_isless(a, b) * 4
       + __builtin_islessequal(a, b) * 8 + __builtin_islessgreater(a, b) * 16 + __builtin_isunordered(a, b) * 32;
    r += __builtin_isnan(__builtin_nan("")) + __builtin_isnan(__builtin_nanf("")) * 2
       + __builtin_isnan(__builtin_nans("")) * 4 + __builtin_isnan(__builtin_nansf("")) * 8;
    r += __builtin_isunordered(fa, fb) * 128 + __builtin_isless(fa, fb) * 256;
    return r;
}
IN double fp_math_extra(double a, double b, float fa, float fb) {
    double x = __builtin_fabs(a);
    float fx = __builtin_fabsf(fa);
    double r = __builtin_roundeven(a) + __builtin_roundevenf(fa);
    if (__builtin_isfinite(a) && __builtin_isfinite(b) && b != 0.0) r += __builtin_fmod(a, b);
    if (__builtin_isfinite(fa) && __builtin_isfinite(fb) && fb != 0.0f) r += __builtin_fmodf(fa, fb);
    /* Separate inputs keep the reference from combining the calls into a
     * single operation with different rounding. */
    if (x < 20.0) r += __builtin_sin(a) + __builtin_cos(b) + __builtin_exp(a * 0.25) + __builtin_exp2(a * 0.25);
    if (fx < 20.0f) r += __builtin_sinf(fa) + __builtin_cosf(fb) + __builtin_expf(fa * 0.25f) + __builtin_exp2f(fa * 0.25f);
    if (x > 0.0 && x < 1e20) r += __builtin_log(x) + __builtin_log2(x) + __builtin_log10(x);
    if (fx > 0.0f && fx < 1e20f) r += __builtin_logf(fx) + __builtin_log2f(fx) + __builtin_log10f(fx);
    r += (double)__builtin_arm_jcvt(a) + __builtin_arm_rint32z(a) + __builtin_arm_rint32zf(fa)
       + __builtin_arm_rint32x(a) + __builtin_arm_rint32xf(fa) + __builtin_arm_rint64z(a) + __builtin_arm_rint64x(a);
    r += __builtin_fdim(a, b) + __builtin_fdimf(fa, fb);
    if (x < 10.0 && x > 0.1) r += __builtin_powi(a, 5) + __builtin_powi(a, -3) + __builtin_powif(fa, 4);
    if (x < 1e12) r += (double)__builtin_lrint(a) + (double)__builtin_lround(a) + (double)__builtin_llrintf(fa) + (double)__builtin_llroundf(fa);
    return r;
}
IN int mem_str_builtins(uint8_t c, int n) {
    char a[32], b[32];
    __builtin_memset(a, (int)c, 16);
    __builtin_bzero(a + 16, 16);
    __builtin___memset_chk(b, (int)(c ^ 1), 16, __builtin_object_size(b, 0));
    __builtin_bzero(b + 16, 16);
    char *ep = (char *)__builtin_mempcpy(b, a, 8);
    int mc1 = __builtin_memcmp(a, b, 8), mc2 = __builtin_memcmp(a, b, 16);
    int r = (int)(ep - b) + (mc1 == 0 ? 1 : 0) + (mc2 < 0 ? -1 : mc2 > 0 ? 1 : 0) * 4 + (__builtin_bcmp(a, b, 8) == 0 ? 16 : 0);
    a[12] = 'Z';
    char *found = (char *)__builtin_memchr(a, 'Z', 16);
    r += found ? (int)(found - a) : -1;
    char s1[32], s2[32];
    __builtin___strcpy_chk(s1, "hello", __builtin_object_size(s1, 0));
    char *stp = __builtin_stpcpy(s2, "world");
    r += (int)__builtin_strlen(s1) + (int)(stp - s2) * 100 + (n & 7);
    int sc = __builtin_strcmp(s1, s2), snc = __builtin_strncmp(s1, "helXX", 3);
    r += (sc < 0 ? -1 : sc > 0 ? 1 : 0) * 1000 + (snc == 0 ? 1 : 0) * 2000;
    __builtin___strcat_chk(s1, "!", __builtin_object_size(s1, 0));
    __builtin___strncat_chk(s1, "abcdef", 3, __builtin_object_size(s1, 0));
    char s3[16];
    __builtin___strncpy_chk(s3, s1, 12, __builtin_object_size(s3, 0));
    s3[12] = 0;
    size_t l1 = __builtin___strlcpy_chk(s2, s1, sizeof s2, __builtin_object_size(s2, 0));
    size_t l2 = __builtin___strlcat_chk(s2, "_end", sizeof s2, __builtin_object_size(s2, 0));
    char *c1 = __builtin_strchr(s2, 'l'), *c2 = __builtin_strrchr(s2, 'l');
    char *ss = __builtin_strstr(s2, "lo!ab"), *pb = __builtin_strpbrk(s2, "xyz!");
    size_t sp1 = __builtin_strspn(s2, "helo"), sp2 = __builtin_strcspn(s2, "!_");
    char mc_dst[16];
    char *mcp = (char *)__builtin___memccpy_chk(mc_dst, s2, '!', 12, __builtin_object_size(mc_dst, 0));
    int ci1 = __builtin_strcasecmp("AbCd", "aBcD"), ci2 = __builtin_strncasecmp("AbXy", "abZZ", 2);
    return r + (int)l1 + (int)l2 + (c1 ? (int)(c1 - s2) : -1) + (c2 ? (int)(c2 - s2) : -1)
         + (ss ? (int)(ss - s2) : -1) + (pb ? (int)(pb - s2) : -1) + (int)sp1 + (int)sp2 + s3[5]
         + (mcp ? (int)(mcp - mc_dst) : -1) + (ci1 == 0 ? 1 : 0) + (ci2 == 0 ? 2 : 0);
}
IN int hint_and_type_builtins(int a, int *p) {
    int side = 0;
    __builtin_assume(++side > 0);
    __builtin_prefetch(p, 0, 3);
    int *q = (int *)__builtin_assume_aligned(p, 4);
    long e = __builtin_expect_with_probability(a, 1, 0.9);
    long u = __builtin_unpredictable(a + 1);
    int tc = __builtin_types_compatible_p(int, const int)
           + __builtin_types_compatible_p(int, unsigned int) * 2
           + __builtin_types_compatible_p(long, long long) * 4;
    int ch = __builtin_choose_expr(1, a + 10, (void)p);
    int ch2 = __builtin_choose_expr(0, (void)p, a + 20);
    return (int)e + (int)u + tc * 100 + ch + ch2 + side * 1000 + (q == p);
}
typedef uint32_t UFour __attribute__((ext_vector_type(4)));
IN int64_t elementwise_and_reduce(Float4 fa, Float4 fb, IFour ia, IFour ib, UFour ua, UFour ub) {
    Float4 f1 = __builtin_elementwise_min(fa, fb) + __builtin_elementwise_max(fa, fb);
    Float4 f2 = __builtin_elementwise_abs(fa) + __builtin_elementwise_roundeven(fb);
    Float4 f3 = __builtin_elementwise_ceil(fa) + __builtin_elementwise_floor(fb) + __builtin_elementwise_trunc(fa);
    Float4 f4 = __builtin_elementwise_fma(fa, fb, (Float4){1, 2, 3, 4}) + __builtin_elementwise_copysign(fa, fb);
    IFour i1 = __builtin_elementwise_min(ia, ib) + __builtin_elementwise_max(ia, ib);
    IFour i2 = __builtin_elementwise_add_sat(ia, ib) ^ __builtin_elementwise_sub_sat(ia, ib);
    UFour u1 = __builtin_elementwise_add_sat(ua, ub) ^ __builtin_elementwise_sub_sat(ua, ub);
    UFour u2 = __builtin_elementwise_popcount(ua) + __builtin_elementwise_bitreverse(ub);
    UFour u3 = __builtin_elementwise_bitreverse(ua) ^ u2;
    int64_t red = (int64_t)__builtin_reduce_add(i1) + __builtin_reduce_mul(i2)
                + __builtin_reduce_and(i1) + __builtin_reduce_or(i2) + __builtin_reduce_xor(i1)
                + __builtin_reduce_min(ia) + __builtin_reduce_max(ib)
                + (int64_t)__builtin_reduce_min(u1) + (int64_t)__builtin_reduce_max(u2) + (int64_t)__builtin_reduce_xor(u3);
    float rf = __builtin_reduce_min(f1 + f2) + __builtin_reduce_max(f3 + f4);
    int smin = __builtin_elementwise_min(ia.x, ib.x) + __builtin_elementwise_add_sat(ia.y, ib.y);
    return red + smin + (__builtin_isfinite(rf) ? (int64_t)__builtin_truncf(rf > 1e6f ? 1e6f : rf < -1e6f ? -1e6f : rf) : 0);
}
IN double libm_builtins_d(double a, double b) {
    double x = __builtin_isfinite(a) ? (a > 0.9 ? 0.9 : a < -0.9 ? -0.9 : a) : 0.25;
    double y = __builtin_isfinite(b) ? (b > 2.0 ? 2.0 : b < -2.0 ? -2.0 : b) : 0.5;
    double pos = __builtin_fabs(x) + 1.5;
    int e = 0, q = 0;
    double ip = 0.0, s = 0.0, c = 0.0;
    __builtin_sincos(x, &s, &c);
    double r = __builtin_acos(x) + __builtin_asin(x) + __builtin_atan(y) + __builtin_atan2(y, pos)
             + __builtin_tan(x) + __builtin_sinh(x) + __builtin_cosh(x) + __builtin_tanh(y)
             + __builtin_asinh(y) + __builtin_acosh(pos) + __builtin_atanh(x * 0.5)
             + __builtin_cbrt(y) + __builtin_erf(y) + __builtin_erfc(y) + __builtin_expm1(x)
             + __builtin_exp10(x) + __builtin_log1p(x * 0.5) + __builtin_logb(pos)
             + __builtin_lgamma(pos) + __builtin_tgamma(pos)
             + __builtin_hypot(x, y) + __builtin_pow(pos, x) + __builtin_nextafter(x, y)
             + __builtin_nexttoward(x, (long double)y) + __builtin_remainder(y, pos)
             + __builtin_frexp(pos, &e) + (double)e + __builtin_ldexp(x, 2)
             + __builtin_scalbn(x, -1) + __builtin_scalbln(x, 1L) + (double)__builtin_ilogb(pos)
             + __builtin_modf(y * 3.5, &ip) + ip + __builtin_remquo(y, pos, &q) + (double)q
             + s + c + __builtin_canonicalize(a) + __builtin_fmaximum_num(a, b) + __builtin_fminimum_num(a, b);
    long double lx = (long double)x, lpos = (long double)pos;
    r += (double)(__builtin_acosl(lx) + __builtin_powl(lpos, lx) + __builtin_exp10l(lx) + __builtin_tgammal(lpos));
    return r;
}
IN float libm_builtins_f(float a, float b) {
    float x = __builtin_isfinite(a) ? (a > 0.9f ? 0.9f : a < -0.9f ? -0.9f : a) : 0.25f;
    float y = __builtin_isfinite(b) ? (b > 2.0f ? 2.0f : b < -2.0f ? -2.0f : b) : 0.5f;
    float pos = __builtin_fabsf(x) + 1.5f;
    int e = 0, q = 0;
    float ip = 0.0f, s = 0.0f, c = 0.0f;
    __builtin_sincosf(x, &s, &c);
    return __builtin_acosf(x) + __builtin_asinf(x) + __builtin_atanf(y) + __builtin_atan2f(y, pos)
         + __builtin_tanf(x) + __builtin_sinhf(x) + __builtin_coshf(x) + __builtin_tanhf(y)
         + __builtin_asinhf(y) + __builtin_acoshf(pos) + __builtin_atanhf(x * 0.5f)
         + __builtin_cbrtf(y) + __builtin_erff(y) + __builtin_erfcf(y) + __builtin_expm1f(x)
         + __builtin_exp10f(x) + __builtin_log1pf(x * 0.5f) + __builtin_logbf(pos)
         + __builtin_lgammaf(pos) + __builtin_tgammaf(pos)
         + __builtin_hypotf(x, y) + __builtin_powf(pos, x) + __builtin_nextafterf(x, y)
         + __builtin_nexttowardf(x, (long double)y) + __builtin_remainderf(y, pos)
         + __builtin_frexpf(pos, &e) + (float)e + __builtin_ldexpf(x, 2)
         + __builtin_scalbnf(x, -1) + __builtin_scalblnf(x, 1L) + (float)__builtin_ilogbf(pos)
         + __builtin_modff(y * 3.5f, &ip) + ip + __builtin_remquof(y, pos, &q) + (float)q
         + s + c + __builtin_canonicalizef(a) + __builtin_fmaximum_numf(a, b) + __builtin_fminimum_numf(a, b);
}
IN int fp_class_and_align(double a, float fa, uint64_t u, void *p) {
    int r = __builtin_flt_rounds()
          + __builtin_iszero(a) * 4 + __builtin_iszero(fa) * 8
          + __builtin_issubnormal(a) * 16 + __builtin_issubnormal(fa) * 32
          + __builtin_issignaling(a) * 64 + __builtin_issignaling(fa) * 128;
    r += (__builtin_isfpclass(a, 0x001) << 8)  + (__builtin_isfpclass(a, 0x002) << 9)
       + (__builtin_isfpclass(a, 0x004) << 10) + (__builtin_isfpclass(a, 0x008) << 11)
       + (__builtin_isfpclass(a, 0x010) << 12) + (__builtin_isfpclass(a, 0x020) << 13)
       + (__builtin_isfpclass(a, 0x040) << 14) + (__builtin_isfpclass(a, 0x080) << 15)
       + (__builtin_isfpclass(a, 0x100) << 16) + (__builtin_isfpclass(a, 0x200) << 17);
    r ^= (__builtin_isfpclass(fa, 0x001) << 18) + (__builtin_isfpclass(fa, 0x002) << 19)
       + (__builtin_isfpclass(fa, 0x004) << 20) + (__builtin_isfpclass(fa, 0x008) << 21)
       + (__builtin_isfpclass(fa, 0x010) << 22) + (__builtin_isfpclass(fa, 0x020) << 23)
       + (__builtin_isfpclass(fa, 0x040) << 24) + (__builtin_isfpclass(fa, 0x080) << 25)
       + (__builtin_isfpclass(fa, 0x100) << 26) + (__builtin_isfpclass(fa, 0x200) << 27);
    double sub_d = 1e-310;
    float sub_f = 1e-40f;
    r += __builtin_issubnormal(sub_d) + __builtin_issubnormal(sub_f) * 2
       + __builtin_isfpclass(-0.0, 0x20) * 4 + __builtin_isfpclass(0.0, 0x40) * 8
       + __builtin_issignaling(__builtin_nans("")) * 16 + __builtin_issignaling(__builtin_nan("")) * 32;
    uint64_t up = __builtin_align_up(u & 0xffffULL, 16);
    uint64_t dn = __builtin_align_down(u & 0xffffULL, 16);
    int al = __builtin_is_aligned(up, 16) + __builtin_is_aligned(p, 8) * 2
           + ((char *)__builtin_align_up(p, 8) - (char *)__builtin_align_down(p, 8));
    return r + (int)(up - dn) + al;
}
IN float elementwise_trig_and_minmax(Float4 fa, Float4 fb) {
    Float4 x = __builtin_elementwise_min(__builtin_elementwise_max(fa, (Float4){-0.8f, -0.8f, -0.8f, -0.8f}),
                                         (Float4){0.8f, 0.8f, 0.8f, 0.8f});
    Float4 p = __builtin_elementwise_abs(x) + (Float4){1.1f, 1.2f, 1.3f, 1.4f};
    Float4 v = __builtin_elementwise_acos(x) + __builtin_elementwise_asin(x) + __builtin_elementwise_atan(x)
             + __builtin_elementwise_tan(x) + __builtin_elementwise_sinh(x) + __builtin_elementwise_cosh(x)
             + __builtin_elementwise_tanh(x) + __builtin_elementwise_exp10(x)
             + __builtin_elementwise_atan2(x, p) + __builtin_elementwise_pow(p, x)
             + __builtin_elementwise_canonicalize(x);
    Float4 z = (Float4){-0.0f, 0.0f, 1.0f, -2.0f};
    Float4 w = (Float4){0.0f, -0.0f, -1.0f, 2.0f};
    Float4 mm = __builtin_elementwise_maximum(z, w) + __builtin_elementwise_minimum(z, w);
    float r = __builtin_reduce_maximum(v) + __builtin_reduce_minimum(v)
            + __builtin_reduce_maximum(mm) + __builtin_reduce_minimum(mm);
    return __builtin_isfinite(r) ? r : 0.0f;
}

#define P41_RELAX_FP _Pragma("clang fp reassociate(on) contract(fast)")
IN float relaxed_add_f(float a, float b) {
    P41_RELAX_FP
    return a + b;
}
IN double relaxed_mul_d(double a, double b) {
#pragma clang fp reassociate(on) contract(fast)
    return a * b;
}
IN float relaxed_contract_on(float a, float b) {
#pragma clang fp contract(on)
    return a + b;
}
IN float relaxed_contract_fast(float a, float b) {
#pragma clang fp contract(fast)
    return a * b;
}
IN float local_contract_off(float a, float b, float c) {
#pragma clang fp contract(off)
    return a * b + c;
}
IN float local_reassociate_apart(float a, float b, float c) {
#pragma clang fp reassociate(on) contract(off)
    return a * b + c;
}
IN double local_standard_apart(double a, double b, double c) {
#pragma STDC FP_CONTRACT OFF
    return a * b + c;
}
IN int fn_name_info(void) {
    return (int)sizeof(__func__) * 1000 + (int)sizeof(__FUNCTION__) * 10 + (__func__[0] == 'f') + (__FUNCTION__[1] == 'n');
}
IN int fn_name_check(int a) {
    const char *s = __func__;
    const char *t = __FUNCTION__;
    return a + s[0] + s[2] + t[3] + t[sizeof(__func__) - 1];
}

/* ---- Half-precision (_Float16) ---- */
IN _Float16 f16_relaxed_add(_Float16 a, _Float16 b) {
#pragma clang fp reassociate(on) contract(fast)
    return a + b;
}
IN _Float16 f16_relaxed_mul(_Float16 a, _Float16 b) {
#pragma clang fp reassociate(on) contract(fast)
    return a * b;
}
IN _Float16 f16_arith(_Float16 a, _Float16 b) {
    _Float16 s = a + b, d = a - b, p = a * b, q = b == 0.0f16 ? a : a / b;
    return -s + d - p + q;
}
IN int f16_cmp(_Float16 a, _Float16 b) {
    return (a < b) | ((a <= b) << 1) | ((a > b) << 2) | ((a >= b) << 3) | ((a == b) << 4) | ((a != b) << 5);
}
IN uint16_t f16_bits(_Float16 x) {
    return __builtin_bit_cast(uint16_t, x);
}
IN int f16_literals_exact(void) {
    int ok = 1;
    ok &= f16_bits(0.0f16) == 0x0000u;
    ok &= f16_bits(-0.0f16) == 0x8000u;
    ok &= f16_bits(1.5F16) == 0x3e00u;
    ok &= f16_bits(0x1.8p0F16) == 0x3e00u;
    ok &= f16_bits(0x1p-24f16) == 0x0001u;
    ok &= f16_bits(0x1p-25f16) == 0x0000u;
    ok &= f16_bits(0x1.0000001p-25f16) == 0x0001u;
    ok &= f16_bits(0x1.8p-24f16) == 0x0002u;
    ok &= f16_bits(0x1.ff8p-15f16) == 0x03ffu;
    ok &= f16_bits(0x1.ffcp-15f16) == 0x0400u;
    ok &= f16_bits(0x1p-14f16) == 0x0400u;
    ok &= f16_bits(65504.0f16) == 0x7bffu;
    ok &= f16_bits(65519.9999999999999999f16) == 0x7bffu;
    ok &= f16_bits(65520.0f16) == 0x7c00u;
    ok &= f16_bits(-65520.0f16) == 0xfc00u;
    ok &= f16_bits(1.00048828125f16) == 0x3c00u;
    ok &= f16_bits(1.00048828125000000000001f16) == 0x3c01u;
    ok &= f16_bits(1.00146484375f16) == 0x3c02u;
    ok &= f16_bits(0.0000000298023223876953125f16) == 0x0000u;
    ok &= f16_bits(0.000000029802322387695312500000000001f16) == 0x0001u;
    ok &= f16_bits(0x1.00200000000000000001p0f16) == 0x3c01u;
    ok &= f16_bits((_Float16)__builtin_inf()) == 0x7c00u;
    ok &= f16_bits((_Float16)(-__builtin_inf())) == 0xfc00u;
    ok &= f16_bits((_Float16)__builtin_nan("")) == 0x7e00u;
    ok &= f16_bits((_Float16)(-__builtin_nan(""))) == 0xfe00u;
    ok &= sizeof(_Float16) == 2 && _Alignof(_Float16) == 2;
    return ok;
}
IN float f16_convert(_Float16 a, int b, double c) {
    _Float16 mixed = a + b;
    double d = (double)mixed + c;
    return (float)mixed + (float)(_Float16)d;
}
IN uint16_t f16_fold_ops(void) {
    _Float16 a = 1.0f16 + 0.5f16;
    _Float16 b = 65504.0f16 + 16.0f16;
    _Float16 c = -0.0f16;
    return f16_bits(a) ^ f16_bits(b) ^ f16_bits(c);
}

IN int pointer_call(int a) { int (*f)(int, int) = divide; return f(a, 3); }
IN __int128 wide_identity(__int128 a) { return a; }

/* ---- Refused ---- */
typedef float Many __attribute__((vector_size(16)));
IN float bad_vector_of_bytes(Many a) { return a[0]; }
IN Float2 bad_part_as_value(Float4 a, Float2 b) { Float2 c = (a.yx = b); return c; }
IN int bad_assembler(int a) { __asm__("nop"); return a; }
IN int bad_goto(int a) { if (a) goto end; a = 2; end: return a; }
IN int bad_block(int a) { int (^b)(void) = ^{ return a; }; return b(); }
IN int bad_static(void) { static int n; return ++n; }
IN int bad_record_callback(int (*f)(Point)) { return f((Point){1, 2}); }
IN int bad_variadic(int a, ...) { return a; }
IN __int128 bad_wide_callback(__int128 (*f)(int)) { return f(3); }
IN __bf16 bad_bf16(__bf16 a) { return a; }
IN __fp16 bad_fp16(__fp16 a) { return a; }
#ifdef P41_UNKNOWN_NAME                    /* no C compiler takes these */
IN int bad_name(int a) { return a + nobody; }
IN int ambig_pick(long a) __attribute__((overloadable)) { return 1; }
IN int ambig_pick(double a) __attribute__((overloadable)) { return 2; }
IN int bad_overload_ambiguous(int a) { return ambig_pick(a); }
IN int bad_nested_function(int a) { int other(int x) { return x; } return other(a); }
#endif
IN float bad_comma(float a, float b, float c) { return (c, a * b) + c; }
IN int bad_escape(void) { return '\x{41}'; }
IN int bad_range(int a) { switch (a) { case 1 ... 4: return 1; } return 0; }
IN void bad_member(struct { __strong id x; } *p, id v) { p->x = v; }
IN float bad_nested_contract(float a, float b, float c) {
    float d = a * b + c;
    {
#pragma clang fp contract(off)
        d -= a * b + c;
    }
    return d;
}
IN float bad_reassociate_off(float a, float b) {
#pragma clang fp reassociate(off)
    return a + b;
}
IN float bad_fp_exceptions(float a, float b) {
#pragma clang fp exceptions(strict)
    return a + b;
}
#ifdef P41_UNKNOWN_NAME
IN float bad_empty_fp_pragma(float a, float b) {
#pragma clang fp
    return a + b;
}
#endif
IN int bad_pretty_function(void) {
    return (int)sizeof(__PRETTY_FUNCTION__);
}
IN int bad_local_pack(void) {
#pragma pack(push, 1)
    struct S { char a; int b; };
#pragma pack(pop)
    return sizeof(struct S);
}
IN int bad_elvis(int a) { return a ?: 3; }
IN void bad_out_object(id *out, id v) { *out = v; }
IN int bad_static_table(int i) { static const int t[] = {1, 2, 3}; return t[i]; }
IN int bad_label(int a) { again: if (a) return 1; return 0; }
IN void bad_free(int *p);
IN void bad_cleanup(int a) { __attribute__((cleanup(bad_free))) int b = a; }
IN size_t bad_hidden_size(void *const p __attribute__((pass_object_size(0)))) { return __builtin_object_size(p, 0); }
IN id bad_weak(id a) { __weak id x = a; return x; }
IN int bad_vla(int n) { int a[n]; return sizeof a; }
IN int bad_range_init(void) { int a[4] = {[0 ... 2] = 1}; return a[1]; }
IN _Complex double bad_complex(double a) { return a; }
IN int bad_generic(int a) { return _Generic(a, int: 1, default: 2); }
IN int bad_struct_object(id a) { struct { id x; } s = {a}; return s.x == a; }
IN int bad_expected(int a) { int b = a; long r = __builtin_expect(a, b++); return b + r; }
IN int bad_target(int a) __attribute__((target("sve"))) { return a; }
IN int bad_swiftcall(int a) __attribute__((swiftcall)) { return a; }
IN int bad_aligned_number(int a) { Int16 v = a; return v + (((size_t)&v) & 15); }
IN int bad_text_array(void) { char t[] = "abc"; return t[1]; }
IN int bad_float_bool(_Bool b) { b += 1.5; return b; }
IN int bad_static_inside(int a) { extern int elsewhere; return a + elsewhere; }
IN int bad_wide_text(void) { return L"abc"[1]; }
IN id bad_literal(void) { return @"abc"; }
IN SEL bad_selector(void) { return @selector(abc); }
IN int bad_try(int a) { @try { a++; } @finally { a--; } return a; }
IN int bad_atomic(_Atomic struct { char b[3]; } *p) { return p != 0; }
IN void *bad_builtin(void) { return __builtin_return_address(0); }
