/*
 * test_bits.c: the bit stream of module files. What is written comes back, a reader may jump to any record, and a file
 * that is cut off or spoiled ends with a reason. Meant to run under the sanitizers as well.
 */
#include "smod_bits.h"

#include <stdio.h>
#include <stdlib.h>

static const uint8_t magic[4] = {0xE2, 0x9C, 0xA8, 0x0E};
static uint64_t state = 88172645463325252u;
static uint64_t chance(uint64_t below) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state % below;
}
#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

enum { RECORDS = 400, MOST = 40 };
typedef struct Sample { uint32_t code, count, size; uint64_t ops[MOST], at; char blob[MOST]; bool has_blob; } Sample;
static Sample samples[RECORDS];

static void fill(void) {
    for (uint32_t i = 0; i < RECORDS; i++) {
        Sample *s = &samples[i];
        s->code = (uint32_t)chance(400);
        s->has_blob = chance(4) == 0;
        s->count = (uint32_t)chance(s->has_blob ? 18 : MOST);
        s->size = s->has_blob ? (uint32_t)chance(MOST) : 0;
        for (uint32_t k = 0; k < s->count; k++) s->ops[k] = chance(3) ? chance(100) : chance(UINT64_MAX) >> chance(64);
        for (uint32_t k = 0; k < s->size; k++) s->blob[k] = (char)chance(256);
    }
}

static void write(BitsWriter *w, Arena *arena) {
    bits_start(w, arena, magic);
    bits_begin(w, 8);
    bits_record(w, 1, (uint64_t[]){7}, 1);
    bits_begin(w, 11);
    for (uint32_t i = 0; i < 18; i++) bits_define(w, i);
    for (uint32_t i = 0; i < RECORDS; i++) {
        Sample *s = &samples[i];
        s->at = bits_at(w);
        if (s->has_blob) bits_blob(w, s->code, s->ops, s->count, s->blob, s->size);
        else bits_record(w, s->code, s->ops, s->count);
    }
    bits_end(w);
    bits_begin(w, 200);
    bits_blob(w, 1, NULL, 0, "image", 5);
    bits_end(w);
    bits_record(w, 2, NULL, 0);
    bits_end(w);
}

static void same(const Sample *s, const BitsRecord *r) {
    CHECK(r->code == s->code && r->count == s->count && r->has_blob == s->has_blob);
    CHECK(!s->count || !memcmp(r->ops, s->ops, s->count * sizeof *s->ops));
    CHECK(r->blob.len == s->size && (!s->size || !memcmp(r->blob.ptr, s->blob, s->size)));
}

static void read_back(const BitsWriter *w, Arena *arena) {
    BitsReader b;
    BitsRecord r;
    CHECK(bits_open(&b, arena, w->bytes.items, w->bytes.count, magic));
    CHECK(bits_next(&b, &r) == BITS_BLOCK && b.block == 8 && bits_enter(&b));
    CHECK(bits_next(&b, &r) == BITS_RECORD && r.code == 1 && r.count == 1 && r.ops[0] == 7);
    CHECK(bits_next(&b, &r) == BITS_BLOCK && b.block == 11 && bits_enter(&b));
    for (uint32_t i = 0; i < RECORDS; i++) {
        CHECK(bits_next(&b, &r) == BITS_RECORD);
        same(&samples[i], &r);
    }
    for (uint32_t i = 0; i < 1000; i++) {
        const Sample *s = &samples[chance(RECORDS)];
        CHECK(bits_seek(&b, s->at) && bits_next(&b, &r) == BITS_RECORD);
        same(s, &r);
    }
    CHECK(!bits_seek(&b, b.size + 64));
    b.why = NULL;
    bits_leave(&b);
    CHECK(bits_next(&b, &r) == BITS_BLOCK && b.block == 200);
    bits_skip(&b);
    CHECK(bits_next(&b, &r) == BITS_RECORD && r.code == 2 && !r.count);
    CHECK(bits_next(&b, &r) == BITS_END_BLOCK && bits_next(&b, &r) == BITS_END);
}

/* Every record and block of a file that may be anything. Always comes to an end. */
static BitsEvent walk(const uint8_t *data, size_t size, Arena *arena) {
    BitsReader b;
    BitsRecord r;
    if (!bits_open(&b, arena, data, size, magic)) return BITS_BAD;
    for (;;) {
        BitsEvent e = bits_next(&b, &r);
        if (e == BITS_BLOCK && !bits_enter(&b)) return BITS_BAD;
        if (e == BITS_END || e == BITS_BAD) return e;
        for (uint32_t i = 0; e == BITS_RECORD && i < r.count; i++) state ^= r.ops[i] & 1;
        for (uint32_t i = 0; e == BITS_RECORD && i < r.blob.len; i++) state ^= (uint8_t)r.blob.ptr[i] & 1;
    }
}

int main(void) {
    Arena arena;
    arena_init(&arena, 0);
    fill();
    BitsWriter w;
    write(&w, &arena);
    CHECK(w.bytes.count % 4 == 0);
    read_back(&w, &arena);
    uint32_t bad = 0, rounds = 3000;
    for (uint32_t i = 0; i < rounds; i++) {
        Arena each;
        arena_init(&each, 0);
        size_t size = i % 2 ? w.bytes.count : chance(w.bytes.count / 4) * 4;
        uint8_t *copy = malloc(size + 1);
        CHECK(copy);
        memcpy(copy, w.bytes.items, size);
        for (uint32_t k = 0; i % 2 && k <= chance(6); k++) copy[4 + chance(size - 4)] ^= (uint8_t)(1u << chance(8));
        bad += walk(copy, size, &each) == BITS_BAD;
        free(copy);
        arena_free(&each);
    }
    CHECK(bad > rounds / 2);
    arena_free(&arena);
    printf("test_bits: %u records written, read and found again; %u of %u spoiled files refused, none crashed\n", RECORDS, bad, rounds);
    return 0;
}
