/* Standalone C caller and callees for the generated foreign ABI probes. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

typedef uint64_t Word;
typedef struct { Word lo, hi; } Pair;
typedef struct { Word a, b, c; } Big;
typedef struct { double x, y, z; } Trio;
typedef int16_t (*Callback)(int8_t, uint16_t);

extern int8_t probe_narrow(int8_t, uint8_t, int16_t, uint16_t, Word, Word, Word, Word,
                           int8_t, uint8_t, int16_t, uint16_t);
extern int16_t probe_callback(Callback, int8_t, uint16_t);
extern Pair probe_pair(Pair, Word, Word, Word, Word, Word, Word, Word, Word);
extern Big probe_big(Word, Word, Word, Word, Word, Word, Word, Big, Word);
extern Trio probe_hfa(Trio, double, double, double, double, double, double, double, double, Word);
extern Word probe_variadic(Word, double, int, double, int, Word, double);

int8_t host_narrow(int8_t, uint8_t, int16_t, uint16_t, Word, Word, Word, Word,
                   int8_t, uint8_t, int16_t, uint16_t);
Pair host_pair(Word, Word, Word, Word, Word, Word, Word, Pair, Word);
Big host_big(Word, Word, Word, Word, Word, Word, Word, Big, Big, Word);
Trio host_hfa(double, double, double, double, double, double, double, Trio, double, Word);
Word host_variadic(Word, double, ...);

int8_t host_narrow(int8_t a, uint8_t b, int16_t c, uint16_t d, Word w, Word x, Word y, Word z,
                   int8_t e, uint8_t f, int16_t g, uint16_t h) {
    CHECK(a == -119 && b == 249 && c == -30401 && d == 60001);
    CHECK(w == 11 && x == 22 && y == 33 && z == UINT64_MAX);
    CHECK(e == -101 && f == 222 && g == -17219 && h == 49001);
    return -118;
}

static int16_t negative(int8_t a, uint16_t b) {
    CHECK(a == -87 && b == 65535);
    return -30999;
}

static int16_t positive(int8_t a, uint16_t b) {
    CHECK(a == 7 && b == 43521);
    return 19781;
}

Pair host_pair(Word a, Word b, Word c, Word d, Word e, Word f, Word g, Pair p, Word tail) {
    CHECK(a == 1 && b == 2 && c == 3 && d == 4 && e == 5 && f == 6 && g == 7);
    CHECK(p.lo == UINT64_C(0x23456789abcdef01) && p.hi == UINT64_C(0x9897969594939291));
    CHECK(tail == 81);
    return (Pair){p.hi + 1, p.lo - 1};
}

Big host_big(Word a, Word b, Word c, Word d, Word e, Word f, Word g, Big left, Big right, Word tail) {
    CHECK(a == 9 && b == 8 && c == 7 && d == 6 && e == 5 && f == 4 && g == 3 && tail == 99);
    CHECK(left.a == UINT64_MAX && left.b == 207 && left.c == 319);
    /* Observe both addresses even when the caller supplied a single value. */
    volatile Big *first = &left, *second = &right;
    first->a = tail;
    CHECK(second->a == UINT64_MAX && second->b == 207 && second->c == 319);
    return (Big){left.a, right.c, right.a - left.b};
}

Trio host_hfa(double a, double b, double c, double d, double e, double f, double g,
              Trio t, double tail, Word marker) {
    CHECK(a == 1 && b == 2 && c == 3 && d == 4 && e == 5 && f == 6 && g == 7);
    CHECK(t.x == -7.5 && t.y == 19.25 && t.z == -321.125);
    CHECK(tail == 18.5 && marker == 801);
    return (Trio){t.z, t.x, t.y + tail};
}

Word host_variadic(Word tag, double fixed, ...) {
    CHECK(tag == 91 && fixed == -6.5);
    va_list ap;
    va_start(ap, fixed);
    int a = va_arg(ap, int);
    double b = va_arg(ap, double);
    int c = va_arg(ap, int);
    Word d = va_arg(ap, Word);
    double e = va_arg(ap, double);
    va_end(ap);
    CHECK(a == -121 && b == 4.125 && c == 60500 && d == UINT64_MAX && e == -999.75);
    return d - tag;
}

int main(void) {
    CHECK(probe_narrow(-101, 222, -17219, 49001, 11, 22, 33, UINT64_MAX,
                       -119, 249, -30401, 60001) == -118);
    CHECK(probe_callback(negative, -87, 65535) == -30999);
    CHECK(probe_callback(positive, 7, 43521) == 19781);
    Pair p = {UINT64_C(0x23456789abcdef01), UINT64_C(0x9897969594939291)};
    Pair r = probe_pair(p, 1, 2, 3, 4, 5, 6, 7, 81);
    CHECK(r.lo == p.hi + 1 && r.hi == p.lo - 1);
    Big big = probe_big(9, 8, 7, 6, 5, 4, 3, (Big){UINT64_MAX, 207, 319}, 99);
    CHECK(big.a == 99 && big.b == 319 && big.c == UINT64_MAX - 207);
    Trio t = probe_hfa((Trio){-7.5, 19.25, -321.125}, 1, 2, 3, 4, 5, 6, 7, 18.5, 801);
    CHECK(t.x == -321.125 && t.y == -7.5 && t.z == 37.75);
    CHECK(probe_variadic(91, -6.5, -121, 4.125, 60500, UINT64_MAX, -999.75) == UINT64_MAX - 91);
    puts("P29 C calls, callback, records, floating aggregates and variadic arguments passed");
    return 0;
}
