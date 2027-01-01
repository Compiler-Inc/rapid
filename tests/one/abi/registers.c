/* Snapshot the native call before any C prologue can reuse the argument
 * registers. Only the exact bytes of live arguments are inspected. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Snapshot {
    uint64_t x[9], self, error, async_context;
    uint8_t v[8][16];
} Snapshot;
_Static_assert(offsetof(Snapshot, v) == 96 && sizeof(Snapshot) == 224, "snapshot layout");

static unsigned next_call;
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "call %u, line %d failed %s\n", next_call, __LINE__, #expr); \
    abort(); \
} } while (0)

#define ENTRY(name, n) ".globl _pin_" #name "\n_pin_" #name ":\nmov w9, #" #n "\nb Lcapture\n"
__asm__(".text\n.p2align 2\n"
        ENTRY(small, 1)
        ENTRY(text, 2)
        ENTRY(pair, 3)
        ENTRY(wide, 4)
        ENTRY(wideReg, 5)
        ENTRY(mixed, 6)
        ENTRY(float, 7)
        ENTRY(vector, 8)
        ENTRY(optional, 9)
        ENTRY(indirect, 10)
        ENTRY(tuple, 11)
        ENTRY(meta, 12)
        ENTRY(inoutArg, 13)
        ENTRY(sret, 14)
        ENTRY(object, 15)
        ENTRY(plain, 16)
        ENTRY(modify, 17)
        ENTRY(signed, 18)
        ENTRY(hfa, 19)
        ENTRY(hfaStack, 20)
        ENTRY(variadic, 21)
        ENTRY(cRecord, 22)
        ENTRY(cLarge, 23)
        ENTRY(cSplit, 24)
        ENTRY(cSmall, 25)
        "Lcapture:\n"
        "sub sp, sp, #240\n"
        "stp x0, x1, [sp]\n"
        "stp x2, x3, [sp, #16]\n"
        "stp x4, x5, [sp, #32]\n"
        "stp x6, x7, [sp, #48]\n"
        "stp x8, x20, [sp, #64]\n"
        "stp x21, x22, [sp, #80]\n"
        "stp q0, q1, [sp, #96]\n"
        "stp q2, q3, [sp, #128]\n"
        "stp q4, q5, [sp, #160]\n"
        "stp q6, q7, [sp, #192]\n"
        "stp x29, x30, [sp, #224]\n"
        "add x29, sp, #224\n"
        "mov x0, sp\n"
        "add x1, sp, #240\n"
        "mov w2, w9\n"
        "bl _verify_snapshot\n"
        "ldp x29, x30, [sp, #224]\n"
        "add sp, sp, #240\n"
        "ret\n");

static uint64_t read_at(const void *p, unsigned offset, unsigned size) {
    uint64_t word = 0;
    CHECK(size <= sizeof(word));
    memcpy(&word, (const uint8_t *)p + offset, size);
    return word;
}

#define STACK(k, n) read_at(sp, k, n)
#define FREG(k, n) read_at(s->v[k], 0, n)
#define BITS(t, v) read_at(&(t){v}, 0, sizeof(t))
static const float vec[4] = {1, 2, 3, 4};

void verify_snapshot(const Snapshot *s, const uint8_t *sp, unsigned call);
void verify_snapshot(const Snapshot *s, const uint8_t *sp, unsigned call) {
    const uint64_t *x = s->x;
    CHECK(call == ++next_call);
    CHECK(!((uintptr_t)sp & 15));
    unsigned head = call == 1 || call == 7 ? 8 : call >= 2 && call <= 4 ? 7 : 0;
    for (unsigned i = 0; i < head; ++i) CHECK(x[i] == i + 1);
    switch (call) {
    case 1:
        CHECK(STACK(0, 1) == 9 && STACK(1, 1) == 10 && STACK(2, 2) == 0x1213);
        CHECK(STACK(4, 1) == 14 && STACK(8, 4) == 0xaabbccdd && (STACK(12, 1) & 1));
        CHECK(STACK(16, 8) == 0x16171819 && STACK(24, 1) == 20);
        break;
    case 2:
        CHECK(x[7] == STACK(16, 8) && STACK(0, 8) == STACK(24, 8));
        CHECK(STACK(8, 8) == 0x48);
        break;
    case 3:
        CHECK(x[7] == 10 && STACK(0, 8) == 11 && STACK(8, 2) == 12);
        break;
    case 4:
        CHECK(STACK(0, 8) == 0x5678 && STACK(8, 8) == 0x1234 && STACK(16, 1) == 0x15);
        CHECK(STACK(32, 8) == 0x5679 && STACK(40, 8) == 0x1234);
        break;
    case 5:
        CHECK(x[0] == 1 && x[1] == 0x5678 && x[2] == 0x1234 && x[3] == 4);
        break;
    case 6:
        CHECK((x[0] & UINT64_C(0xffffff00ff)) == UINT64_C(0x2300220021));
        CHECK(x[1] == UINT64_C(0x2222222211111111) && (uint16_t)x[2] == 0x33);
        CHECK(FREG(0, 8) == BITS(double, 3.25) && (uint8_t)x[3] == 0x41 && x[4] == 0x50);
        break;
    case 7:
        for (unsigned i = 0; i < 8; ++i) CHECK(FREG(i, 8) == BITS(double, i + 1));
        CHECK(STACK(0, 4) == BITS(float, 1.5) && STACK(4, 2) == 0x4100);
        CHECK(STACK(8, 8) == BITS(double, 3.5) && STACK(16, 4) == BITS(float, 4.5));
        CHECK(STACK(20, 1) == 0x81);
        break;
    case 8:
        for (unsigned i = 0; i < 8; ++i) CHECK(!memcmp(s->v[i], vec, sizeof(vec)));
        CHECK(!memcmp(sp, vec, sizeof(vec)));
        CHECK(STACK(16, 4) == BITS(float, 5) && STACK(20, 4) == BITS(float, 6));
        CHECK(!memcmp(sp + 32, vec, sizeof(vec)));
        break;
    case 9:
        CHECK((x[0] & 0x100) && x[1] == 17 && !(uint8_t)x[2]);
        CHECK(x[3] == BITS(double, 3.5) && !(uint8_t)x[4] && (uint32_t)x[5] == 0x030201);
        CHECK(x[6] == 7 && !(uint8_t)x[7] && STACK(0, 2) == 99);
        break;
    case 10: {
        const void *a = (const void *)(uintptr_t)x[0];
        const void *b = (const void *)(uintptr_t)x[1];
        const void *c = (const void *)(uintptr_t)x[2];
        CHECK(read_at(a, 0, 8) == 9 && read_at(a, 32, 8) == 5);
        CHECK(read_at(b, 0, 8) == 0x127 && read_at(c, 0, 8) == 0x82);
        CHECK(read_at(b, 24, 8) && read_at(b, 24, 8) == read_at(c, 24, 8));
        CHECK(read_at(c, 32, 8) && (uint8_t)x[3] == 0x39);
        break;
    }
    case 11:
        for (unsigned i = 0; i < 8; ++i) CHECK((i < 3 ? (uint8_t)x[i] : x[i]) == i + 0x91);
        CHECK(STACK(0, 8) == 0x99);
        break;
    case 12:
        CHECK((uint8_t)x[0] == 1 && (uint8_t)x[1] == 0 && x[2] && x[2] == x[3]);
        break;
    case 13:
        CHECK(*(uint64_t *)(uintptr_t)x[0] == 0x42 && x[1] == 0x67);
        *(uint64_t *)(uintptr_t)x[0] = x[1];
        break;
    case 14:
        CHECK(x[0] == 9 && x[1] == 10 && x[8]);
        for (unsigned i = 0; i < 5; ++i) ((uint64_t *)(uintptr_t)x[8])[i] = (i + 1) * 10;
        break;
    case 15:
        CHECK(s->self && s->self == x[0]);
        break;
    case 16:
        CHECK(x[0] == 1 && x[1] == 2 && x[2] == 3);
        break;
    case 17:
        CHECK(x[0] == 4 && *(uint64_t *)(uintptr_t)s->self == 2);
        *(uint64_t *)(uintptr_t)s->self = 4;
        break;
    case 18:
        CHECK((uint32_t)x[0] == (uint32_t)-4 && (uint32_t)x[1] == 211);
        CHECK((uint32_t)x[2] == (uint32_t)-1234 && (uint32_t)x[3] == 49152);
        break;
    case 19:
        CHECK(x[0] == 6 && FREG(0, 4) == BITS(float, 2.0));
        CHECK(FREG(1, 4) == BITS(float, 3.0) && FREG(2, 4) == BITS(float, 4.0));
        break;
    case 20:
        CHECK(FREG(6, 8) == BITS(double, 7.0) && STACK(0, 4) == BITS(float, 2.0));
        CHECK(STACK(4, 4) == BITS(float, 3.0) && STACK(8, 4) == BITS(float, 4.0));
        CHECK(STACK(12, 4) == BITS(float, 9.0));
        break;
    case 21:
        CHECK(x[0] == 12 && FREG(0, 8) == BITS(double, 2.0));
        CHECK(STACK(0, 4) == 3 && STACK(8, 8) == BITS(double, 4.0) && STACK(16, 4) == 5);
        break;
    case 22:
        CHECK(x[0] == BITS(double, 2.0) && (uint32_t)x[1] == 4 && x[2] == 5);
        break;
    case 23:
        CHECK(read_at((const void *)(uintptr_t)x[0], 16, 8) == 7 && x[1] == 8);
        break;
    case 24:
        CHECK(x[6] == 7 && STACK(0, 8) == BITS(double, 2.0));
        CHECK(STACK(8, 4) == 4 && STACK(16, 8) == 9);
        break;
    case 25:
        CHECK(STACK(0, 1) == 9 && STACK(1, 1) == 10 && STACK(2, 2) == 11 && STACK(4, 4) == 12);
        break;
    default: abort();
    }
}
typedef struct { float a, b, c; } Trio;
typedef struct { double a; uint32_t b; } NonUniform;
typedef struct { uint64_t a, b, c; } Triple;
typedef uint64_t Word;
extern void pin_signed(int8_t, uint8_t, int16_t, uint16_t);
extern void pin_hfa(Trio, Word);
extern void pin_hfaStack(double, double, double, double, double, double, double, Trio, float);
extern void pin_variadic(Word, double, ...);
extern void pin_cRecord(NonUniform, Word);
extern void pin_cLarge(Triple, Word);
extern void pin_cSplit(Word, Word, Word, Word, Word, Word, Word, NonUniform, Word);
extern void pin_cSmall(Word, Word, Word, Word, Word, Word, Word, Word, uint8_t, uint8_t, uint16_t, uint32_t);

void pin_finish(void);
void pin_finish(void) {
    pin_signed(-4, 211, -1234, 49152);
    pin_hfa((Trio){2, 3, 4}, 6);
    pin_hfaStack(1, 2, 3, 4, 5, 6, 7, (Trio){2, 3, 4}, 9);
    pin_variadic(12, 2.0, (uint8_t)3, 4.0f, (uint16_t)5);
    pin_cRecord((NonUniform){2.0, 4}, 5);
    pin_cLarge((Triple){5, 6, 7}, 8);
    pin_cSplit(1, 2, 3, 4, 5, 6, 7, (NonUniform){2.0, 4}, 9);
    pin_cSmall(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12);
    CHECK(next_call == 25);
    printf("arm64 physical calls: %u passed\n", next_call);
}
