/* What the tables say about frames of every form, and that code whose frame nobody can leave is refused. */
#include "check.h"
#include "em_internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct Case {
    const char *name;
    uint32_t words[12];
    bool says_saves;
    uint32_t saves;
    uint32_t form;                 /* 0: refused */
    uint8_t rules[16];             /* of the long form, behind "advance, x29 + entry, x30, x29" */
} Case;

#define RET      0xD65F03C0u
#define PUSH     0xA9BF7BFDu         /* stp x29, x30, [sp, #-16]! */
#define MOV_FP   0x910003FDu
#define POP      0xA8C17BFDu         /* ldp x29, x30, [sp], #16 */
#define CALL     0x94000001u
#define NOP_CODE 0xD503201Fu
enum { X19 = 1 << 19, X20 = 1 << 20, X27 = 1 << 27, X28 = 1 << 28 };

static const Case cases[] = {
    {"_leaf", {RET}, .form = 0x02000000},
    {"_leaf_with_stack", {0xD10083FF, 0x910083FF, RET}, .form = 0x02002000},
    {"_plain", {PUSH, MOV_FP, CALL, POP, RET}, .form = 0x04000000},
    {"_looks_first", {0xB4000060, RET, PUSH, MOV_FP, CALL, POP, RET}, .form = 0x04000000},
    /* stp x20, x19, [x29, #-16]; stp x28, x27, [x29, #-32] */
    {"_pairs", {PUSH, MOV_FP, 0xD100C3FF, 0xA93F4FB4, 0xA93E6FBC, CALL, RET}, .says_saves = true, .saves = X19 | X20 | X27 | X28, .form = 0x04000011},
    /* the same as the stock compiler opens it: stp x20, x19, [sp, #-32]!; stp x29, x30, [sp, #16]; add x29, sp, #16 */
    {"_pairs_first", {0xA9BE4FF4, 0xA9017BFD, 0x910043FD, CALL, RET}, .form = 0x04000001},
    /* stp d9, d8, [sp, #-32]! */
    {"_floats", {0x6DBE23E9, 0xA9017BFD, 0x910043FD, CALL, RET}, .form = 0x04000100},
    /* str x20, [x29, #-16]: alone in its pair */
    {"_single", {PUSH, MOV_FP, 0xD10043FF, 0xF81F03B4, CALL, RET}, .says_saves = true, .saves = X20, .form = 0x03000000, .rules = {0x94, 4}},
    /* stp x29, x30, [sp, #-32]!; str x19, [sp, #16]; mov x29, sp: they lie above x29 */
    {"_above", {0xA9BE7BFD, 0xF9000BF3, MOV_FP, CALL, RET}, .form = 0x03000000, .rules = {0x93, 2}},
    /* what is stored behind the saves is no save: str x20, [x29, #-24] */
    {"_argument", {PUSH, MOV_FP, 0xD10083FF, 0xA93F4FB4, 0xF81E83B4, CALL, RET}, .says_saves = true, .saves = X19 | X20, .form = 0x04000001},
    {"_no_frame", {CALL, RET}, .form = 0},
    {"_calls_first", {CALL, PUSH, MOV_FP, RET}, .form = 0},
    {"_not_saved", {PUSH, MOV_FP, NOP_CODE, RET}, .says_saves = true, .saves = X19},
    {"_too_late", {PUSH, MOV_FP, CALL, 0xF81F03B3, RET}, .says_saves = true, .saves = X19},
    {"_half", {0xF81F0FF3, NOP_CODE, RET}, .form = 0},                         /* str x19, [sp, #-16]! and no frame */
};

static EmModule *open_module(OneCx *cx, CgModule *cg) {
    cg_mod_init(cg, "Unwind");
    return em_module_new(cx, ir_module_new(cx), cg);
}

static void add(EmModule *em, const Case *c) {
    const int text = em->cg->secs.text;
    const uint32_t start = (uint32_t)em->me->secs[text].len;
    me_def_here(em->me, c->name, text, true, false, false);
    for (uint32_t i = 0; i < 12 && c->words[i]; i++) me_emit_u32(em->me, text, c->words[i]);
    CHECK(em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start, .symbol = c->name,
                                 .end = (uint32_t)em->me->secs[text].len, .says_saves = c->says_saves, .saves = c->saves}));
}

static const MeSec *section(const MeBuilder *me, const char *name) {
    for (int i = 0; i < me->nsecs; i++) if (!strcmp(me->secs[i].sectname, name)) return &me->secs[i];
    return NULL;
}

static uint32_t word(const MeSec *s, size_t at) {
    uint32_t w = 0;
    if (CHECK(at + 4 <= s->len)) memcpy(&w, s->data + at, 4);
    return w;
}

static void refused(const Case *c) {
    OneCx *cx = one_test_cx("Unwind");
    CgModule *cg = calloc(1, sizeof(*cg));
    EmModule *em = open_module(cx, cg);
    add(em, c);
    CHECK(!em_unwind(em) && cx->refusals.count == 1);
    if (cx->refusals.count) CHECK(cx->refusals.items[0].why == ONE_WHY_BUG && strstr(cx->refusals.items[0].text, c->name));
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
}

/* Every entry of the long form: its length, the way back to the common part, the code and the rules. */
static void check_long(const MeSec *s, const Case *c, uint32_t size, size_t *at) {
    const uint32_t length = word(s, *at);
    CHECK((length + 4) % 8 == 0 && word(s, *at + 4) == *at + 4 && word(s, *at + 16) == size);
    const uint8_t *rules = s->data + *at + 24;
    CHECK(rules[0] == 0 && rules[1] >> 6 == 1 && rules[2] == 0x0c && rules[3] == 29);
    const uint8_t entry = c->rules[0] == 0x93 ? 32 : 16;
    CHECK(rules[4] == entry && rules[5] == 0x9e && rules[6] == entry / 8 - 1 && rules[7] == 0x9d && rules[8] == entry / 8);
    CHECK(!memcmp(rules + 9, c->rules, strlen((const char *)c->rules)));
    *at += length + 4;
}

int main(void) {
    OneCx *cx = one_test_cx("Unwind");
    CgModule *cg = calloc(1, sizeof(*cg));
    EmModule *em = open_module(cx, cg);
    const uint32_t count = sizeof(cases) / sizeof(cases[0]);
    for (uint32_t i = 0; i < count; i++) if (cases[i].form) add(em, &cases[i]);
    CHECK(em_unwind(em) && one_clean_since(cx, 0));
    const MeSec *table = section(em->me, "__compact_unwind"), *lengthy = section(em->me, "__eh_frame");
    if (CHECK(table && lengthy)) {
        size_t row = 0, at = word(lengthy, 0) + 4;
        CHECK(at % 8 == 0);
        for (uint32_t i = 0; i < count; i++) {
            const Case *c = &cases[i];
            if (!c->form) continue;
            const EmRange *r = &em->ranges.items[row];
            CHECK(word(table, row * 32) == r->start && word(table, row * 32 + 8) == r->end - r->start);
            if (!CHECK(word(table, row * 32 + 12) == c->form)) fprintf(stderr, "%s: %#x\n", c->name, word(table, row * 32 + 12));
            if (c->form == 0x03000000) check_long(lengthy, c, r->end - r->start, &at);
            row++;
        }
        CHECK(table->len == row * 32 && table->nrels == row && at == lengthy->len);
    }
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    for (uint32_t i = 0; i < count; i++) if (!cases[i].form) refused(&cases[i]);
    return check_done("P27 how frames are left");
}
