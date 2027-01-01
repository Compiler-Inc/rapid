/* Calls both functions of every case with the same operands, most of them limits, and compares the memory they leave. */
#include "cases.h"

#include <CoreFoundation/CoreFoundation.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct Shape { int fp, literal; uint32_t bits, lanes, lane_size, size; } Shape;
typedef struct Row {
    const char *name;
    void (*ref)(void *), (*our)(void *);
    int rule, operand_count;
    Shape operands[MAX_OPERANDS + 1], result;
    const char *type;
} Row;
#include "table.inc"

typedef unsigned __int128 Wide;
enum { ROUNDS = 3000, BLOCK = SLOT * 8 };
static uint64_t literal_words[4];

static uint64_t next(void) {
    static uint64_t s = 88172645463325252u;
    s ^= s << 13;
    s ^= s >> 7;
    return s ^= s << 17;
}

static Wide low(uint32_t bits) { return bits >= 128 ? ~(Wide)0 : ((Wide)1 << bits) - 1; }

/* The limits of the type, their neighbours, and any number. */
static Wide pick(uint32_t bits) {
    Wide top = (Wide)1 << (bits - 1), any = (Wide)next() << 64 | next();
    switch (next() % 12) {
    case 0: return 0;
    case 1: return 1 & low(bits);
    case 2: return low(bits);
    case 3: return top;
    case 4: return top - 1;
    case 5: return (top + 1) & low(bits);
    case 6: return low(bits / 2 ? bits / 2 : 1);
    case 7: return ((Wide)1 << (bits / 2)) & low(bits);
    case 8: return (next() % 200) & low(bits);
    case 9: return (~(Wide)0 - next() % 200) & low(bits);
    case 10: return any >> (128 - bits) >> (next() % bits);
    default: return any & low(bits);
    }
}

static Wide pick_fp(uint32_t bits) {
    static const double some[] = {0, 1, 0.5, 1.5, 2.5, 3.5, 0.1, 1e10, 65504, 65520, 1e-8, 3.14159, 127.5, 1e300, 5e-324, INFINITY, NAN};
    uint64_t n = next();
    if (n % 4 == 0) return pick(bits);
    double d = n % 4 == 1 ? (double)(int64_t)next() / (double)(1ull << next() % 63) : some[next() % 17];
    if (n & 16) d = -d;
    _Float16 h = (_Float16)d;
    float f = (float)d;
    Wide v = 0;
    memcpy(&v, bits == 16 ? (void *)&h : bits == 32 ? (void *)&f : (void *)&d, bits / 8);
    return v;
}

/* A number that the integer type can hold, with a fraction. */
static Wide pick_in_range(uint32_t bits, uint32_t to, int is_signed) {
    uint32_t room = to - (is_signed ? 1 : 0), most = bits == 16 ? 15 : bits == 32 ? 24 : 53;
    if (room > most) room = most;
    double d = (double)(next() >> 1 >> (63 - (1 + next() % room))) + (double)(next() % 4) / 4;
    if (d >= (double)(1ull << room)) d = 1;
    if (room == most && to == 64 && next() % 2 && bits > 16) d *= 512;
    if (is_signed && next() % 2) d = -d;
    _Float16 h = (_Float16)d;
    float f = (float)d;
    if (bits == 16 && (double)h != d) return pick_in_range(bits, to, is_signed);
    if (bits == 32 && (double)f != d) return pick_in_range(bits, to, is_signed);
    Wide v = 0;
    memcpy(&v, bits == 16 ? (void *)&h : bits == 32 ? (void *)&f : (void *)&d, bits / 8);
    return v;
}

static void set(uint8_t *at, Shape t, uint32_t lane, Wide v) {
    if (t.lane_size) { memcpy(at + lane * t.lane_size, &v, t.lane_size); return; }
    at[lane / 8] = (uint8_t)((at[lane / 8] & ~(1u << lane % 8)) | (unsigned)(v & 1) << lane % 8);
}
static Wide get(const uint8_t *at, Shape t, uint32_t lane) {
    Wide v = 0;
    memcpy(&v, at + lane * t.lane_size, t.lane_size);
    return v;
}

static void set_literal(uint8_t *at) {
    uint32_t words = 1 + (uint32_t)(next() % 4);
    for (uint32_t k = 0; k < 4; k++) literal_words[k] = (uint64_t)pick(64);
    uint64_t sign = literal_words[words - 1] >> 63 ? ~(uint64_t)0 : 0;
    for (uint32_t k = words; k < 4; k++) literal_words[k] = sign;
    uint64_t bits = words * 64;
    while (bits > 1 && ((literal_words[(bits - 2) / 64] >> (bits - 2) % 64) & 1) == (sign & 1)) bits--;
    uint64_t value[2] = {(uint64_t)(uintptr_t)literal_words, bits << 8 | (sign & 1)};
    memcpy(at, value, sizeof value);
}

static void obey(const Row *r, uint8_t *block, uint32_t lane) {
    Shape t = r->operands[1];
    uint8_t *second = block + SLOT;
    Wide v = r->operand_count > 1 ? get(second, t, lane) : 0;
    switch (r->rule) {
    case SHIFT: v %= t.bits; break;
    case DIVISOR_S:
        if (v == low(t.bits) && get(block, t, lane) == (Wide)1 << (t.bits - 1)) v = 3;
        if (!v) v = 7;
        break;
    case DIVISOR_U: if (!v) v = 5; break;
    case INDEX: {
        uint64_t flags;
        memcpy(&flags, block + 8, 8);
        v %= ((flags >> 8) + 63) / 64;
        break;
    }
    default: return;
    }
    set(second, t, lane, v & low(t.bits));
}

static void put_index(const Row *r, uint8_t *block) {
    int last = r->operand_count - 1;
    set(block + last * SLOT, r->operands[last], 0, next() % r->operands[0].lanes);
}

static void fill(const Row *r, uint8_t *block) {
    memset(block, 0xA5, BLOCK);
    for (int k = 0; k < SLOT; k += 16) {
        Wide v = pick(128);
        memcpy(block + MEMORY_SLOT * SLOT + k, &v, 16);
    }
    for (int k = 0; k < r->operand_count; k++) {
        Shape t = r->operands[k];
        if (t.literal) set_literal(block + k * SLOT);
        else if (k && r->rule == CONSTANT) memset(block + k * SLOT, 0, t.size);
        else for (uint32_t lane = 0; lane < t.lanes; lane++) set(block + k * SLOT, t, lane,
            r->rule == IN_RANGE_S || r->rule == IN_RANGE_U ? pick_in_range(t.bits, r->result.bits, r->rule == IN_RANGE_S)
            : t.fp ? pick_fp(t.bits) : pick(t.bits));
    }
    if (r->operand_count > 1 && r->rule < LANE)
        for (uint32_t lane = 0; lane < r->operands[1].lanes; lane++) obey(r, block, lane);
    if (r->rule == LANE) put_index(r, block);
}

static void put_word(uint8_t *block, int operand, uint64_t v) { memcpy(block + operand * SLOT, &v, 8); }

/* What depends on where the block is: pointers into its own memory. Called for both copies with the same `n`. */
static void point(const Row *r, uint8_t *block, uint64_t n) {
    uint8_t *memory = block + MEMORY_SLOT * SLOT;
    uint64_t here = (uint64_t)(uintptr_t)memory;
    static CFStringRef object;
    if (!object) object = CFStringCreateWithFormat(NULL, NULL, CFSTR("an object of Objective-C, number %d"), 1);
    uint64_t reference = (uint64_t)(uintptr_t)object;
    switch (r->rule) {
    case MEMORY:
        put_word(block, 0, here);
        if (r->operand_count == 3 && n % 2) memcpy(memory, block + SLOT, 16);
        break;
    case COPY_BYTES:
        put_word(block, 0, here);
        put_word(block, 1, here + 512);
        put_word(block, 2, n % 300);
        break;
    case ARRAY:
        put_word(block, 0, here + n % 8 * 8);
        if (r->operand_count == 3) put_word(block, 1, here + (strstr(r->name, "FrontToBack") ? 64 : strstr(r->name, "BackToFront") ? 0 : 512));
        put_word(block, r->operand_count - 1, n / 8 % 40);
        break;
    case SAME: if (n % 2) memcpy(block + SLOT, block, 16); break;
    case BRIDGE: put_word(block, 0, n % 3 == 0 ? 0 : n % 3 == 1 ? reference | 1ull << 62 : n | 1ull << 63); break;
    case TO_BRIDGE_OBJECT:
        put_word(block, 0, reference);
        put_word(block, 1, (n % 2) << 62);
        break;
    default: break;
    }
}

static void show(const char *what, const uint8_t *at) {
    printf("    %s", what);
    for (int k = 0; k < 24; k++) printf(" %02x", at[k]);
    printf("\n");
}

static const char *running, *side;
static void crashed(int signal) {
    (void)signal;
    dprintf(1, "  CRASH %s, %s\n", running, side);
    _exit(1);
}

static int run(const Row *r) {
    static _Alignas(16) uint8_t given[BLOCK], ref[BLOCK], our[BLOCK];
    for (int round = 0; round < ROUNDS; round++) {
        fill(r, given);
        memcpy(ref, given, BLOCK);
        memcpy(our, given, BLOCK);
        uint64_t n = next();
        point(r, ref, n);
        point(r, our, n);
        running = r->name;
        side = "stock";
        r->ref(ref);
        side = "ours";
        r->our(our);
        int at = r->operand_count * SLOT;
        int memory = MEMORY_SLOT * SLOT;
        /* An Int24 takes four bytes, of which the stock compiler writes three. */
        uint32_t used = (r->result.bits + 7) / 8, whole = r->result.lane_size;
        if (r->result.lanes == 1 && used < whole) memcpy(our + at + used, ref + at + used, whole - used);
        /* A flag for each lane has a byte for each in memory, of which only the first are used. */
        if (r->result.bits == 1 && r->result.lanes > 1)
            memcpy(our + at + (r->result.lanes + 7) / 8, ref + at + (r->result.lanes + 7) / 8, r->result.lanes - (r->result.lanes + 7) / 8);
        if (!memcmp(ref + at, our + at, SLOT) && !memcmp(ref + memory, our + memory, SLOT)) continue;
        printf("  WRONG %s %s\n", r->name, r->type);
        for (int k = 0; k < r->operand_count; k++) show("operand", given + k * SLOT);
        show("stock  ", ref + at);
        show("ours   ", our + at);
        show("memory, stock", ref + memory);
        show("memory, ours ", our + memory);
        return 1;
    }
    return 0;
}

/* The two that cannot be compared: what one gives has to be aligned and usable, and the other has to take it back. */
static int allocate(const Row *alloc, const Row *dealloc) {
    static _Alignas(16) uint8_t block[BLOCK];
    for (int round = 0; round < 200; round++) {
        uint64_t size = 1 + next() % 5000, align = round % 3 ? 16ull << next() % 5 : 0, p;
        put_word(block, 0, size);
        put_word(block, 1, align);
        alloc->our(block);
        memcpy(&p, block + 2 * SLOT, 8);
        if (!p || (align && p % align)) { printf("  WRONG allocRaw\n"); return 1; }
        memset((void *)(uintptr_t)p, 1, size);
        put_word(block, 0, p);
        put_word(block, 1, size);
        put_word(block, 2, align);
        dealloc->our(block);
    }
    return 0;
}

/* The stock compiler takes constant masks only. Any other is compared with what the operation means. */
static int shuffle(const Row *r) {
    static _Alignas(16) uint8_t block[BLOCK], want[SLOT];
    Shape t = r->operands[0], mask = r->operands[2];
    for (int round = 0; round < ROUNDS; round++) {
        fill(r, block);
        memcpy(want, block + 3 * SLOT, SLOT);
        for (uint32_t lane = 0; lane < t.lanes; lane++) {
            uint32_t from = (uint32_t)(next() % (2 * t.lanes));
            set(block + SLOT, t, lane, pick(t.bits));
            set(block + 2 * SLOT, mask, lane, from);
        }
        for (uint32_t lane = 0; lane < t.lanes; lane++) {
            uint32_t from = (uint32_t)get(block + 2 * SLOT, mask, lane);
            set(want, t, lane, get(block + (from < t.lanes ? 0 : SLOT), t, from % t.lanes));
        }
        r->our(block);
        if (memcmp(want, block + 3 * SLOT, SLOT)) { printf("  WRONG %s, any mask\n", r->name); return 1; }
    }
    return 0;
}

int main(void) {
    static const int signals[] = {SIGILL, SIGTRAP, SIGSEGV, SIGBUS, SIGABRT};
    for (int k = 0; k < 5; k++) signal(signals[k], crashed);
    setvbuf(stdout, NULL, _IOLBF, 0);
    int wrong = 0, count = (int)(sizeof rows / sizeof *rows);
    for (int k = 0; k < count; k++) {
        if (rows[k].rule != ALLOCATE) wrong += run(&rows[k]);
        else if (!strcmp(rows[k].name, "allocRaw")) wrong += allocate(&rows[k], &rows[k + 1]);
        if (strstr(rows[k].name, "shuffle")) wrong += shuffle(&rows[k]);
    }
    printf("%d of %d Builtin calls equal the stock compiler's\n", count - wrong, count);
    return wrong != 0;
}
