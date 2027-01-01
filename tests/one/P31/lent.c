/* What a coroutine lends must not lie in its old stack frame. A caller that copies at once would not notice, so this
 * one writes over the stack between the two entries. */
#include <malloc/malloc.h>
#include <stdint.h>
#include <string.h>

/* T4 has five words and is lent by address; of T3's four words the last two are. */
void read4(void) __asm__("_$s1M1QV2r4AA2T4Vvr");
void read3(void) __asm__("_$s1M1QV2r3AA2T3Vvr");

/* Behind two doubles, T27's UInt128 is lent by address; the last one lends a local copy of a UInt128. */
void read27(void) __asm__("_$s1M1QV3r27AA3T27Vvr");
void modify20(void) __asm__("_$s1M1QV3t20AA3T20VvM");

void modify1(void) __asm__("_$s1M1QV2m1AA2T1VvM");       /* a checked access is open while it lends */
void deep(void) __asm__("_$s1M2T4V4deeps5Int64Vvr");
void doomed(void);
long m_last(void);

typedef struct Lent { void (*resume)(void *buffer, uint32_t early); const uint64_t *x[3]; } Lent;
void enter(void *buffer, const void *self, void (*accessor)(void), Lent *out);
__asm__(".text\n.p2align 2\n.globl _enter\n_enter:\n"
        "stp x29, x30, [sp, #-32]!\nmov x29, sp\nstp x20, x19, [sp, #16]\n"
        "mov x20, x1\nmov x19, x3\nblr x2\nstp x0, x1, [x19]\nstp x2, x3, [x19, #16]\n"
        "ldp x20, x19, [sp, #16]\nldp x29, x30, [sp], #32\nret\n");

__attribute__((noinline)) static void overwrite(void) {
    uint8_t junk[65536];
    memset(junk, 0xa5, sizeof(junk));
    __asm__ volatile("" : : "r"(junk) : "memory");       /* or the compiler leaves it out */
}

static int differs(void (*accessor)(void), int reg, uint64_t first, uint32_t count, const uint64_t *self) {
    uint64_t buffer[4];
    Lent lent;
    enter(buffer, self, accessor, &lent);
    overwrite();
    int bad = 0;
    for (uint32_t i = 0; i < count; ++i) bad |= lent.x[reg][i] != first + i;
    lent.resume(buffer, 0);
    return bad;
}

/* The memory of the caller is aligned to 8 bytes only. */
static int misplaced(void (*accessor)(void), const uint64_t *self) {
    _Alignas(16) uint64_t buffer[5];
    Lent lent;
    enter(buffer + 1, self, accessor, &lent);
    int bad = ((uintptr_t)lent.x[0] & 15) != 0;
    lent.resume(buffer + 1, 0);
    return bad;
}

/* Nothing may depend on what was in the memory before. The accessors in this program get theirs here. */
void *malloc(size_t size) {
    void *p = malloc_zone_malloc(malloc_default_zone(), size);
    return p ? memset(p, 0x11, size) : p;
}

static void dirty(void (*accessor)(void), void *self) {
    uint64_t buffer[4];
    Lent lent;
    memset(buffer, 0x11, sizeof(buffer));
    overwrite();
    enter(buffer, self, accessor, &lent);
    overwrite();
    lent.resume(buffer, 0);
}

static int lost(const uint64_t *self) {
    uint64_t buffer[4];
    Lent lent;
    enter(buffer, self, doomed, &lent);
    overwrite();
    return *lent.x[0] != self[0];
}

int main(void) {
    _Alignas(16) uint64_t q[8192];
    for (uint32_t i = 0; i < 8192; ++i) q[i] = i;
    /* p0, p1, T0 to T3 with 1 to 4 words, then T4 */
    return differs(read4, 0, 12, 5, q) | differs(read3, 2, 10, 2, q) |
           (dirty(modify1, q), 0) | (dirty(deep, q + 77), m_last() != 77) << 3 | lost(q + 5) << 4 |
           misplaced(read27, q) << 1 | misplaced(modify20, q) << 2;
}
