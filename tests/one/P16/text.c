/*
 * text.c: names as text. The good ones are parts of stock symbols; from damaged ones no name may come out.
 */
#include "sym_priv.h"
#include "tests.h"
#include "tree.h"

#include <stdio.h>
#include <string.h>

typedef struct Row { const char *name, *symbol; uint32_t len; } Row;       /* symbol NULL: refused */

#define ROW(name, symbol) {name, symbol, sizeof(name) - 1u}
static const Row kRows[] = {
    ROW("user", "$s4user"),
    ROW("a b", "$s0013ab_BcaAEACtda"),
    ROW("\u00E9", "$s003Jca"),
    ROW("class", "$s5class"),
    ROW("$0", "$s2$0"),
    ROW("", NULL),
    ROW("\x80", NULL),                  /* goes on without a start */
    ROW("a\xC3", NULL),                 /* ends too early */
    ROW("a\xE2\x82", NULL),
    ROW("a\xC3z", NULL),
    ROW("\xC0\xAF", NULL),              /* longer than it has to be */
    ROW("\xE0\x80\xAF", NULL),
    ROW("\xF0\x80\x80\xAF", NULL),
    ROW("\xED\xA0\x80", NULL),          /* half of a pair */
    ROW("\xF4\x90\x80\x80", NULL),      /* after the last code point */
    ROW("\xFF", NULL),
};

static bool is_named(OneCx *cx, StrView name, const char *symbol) {
    SymM *m = sym_begin(cx);
    sym_put_source_ident(m, name);
    const char *ours = sym_end(m);
    if (symbol ? ours && !strcmp(ours, symbol) : !ours) return true;
    printf("name of %.*s: %.60s instead of %.60s\n", (int)name.len, name.ptr, ours ? ours : "none", symbol ? symbol : "none");
    return false;
}

/* A name of any length, and more different ones than there are letters. */
static bool long_names(OneCx *cx) {
    enum { SIZE = 1 << 20, COUNT = 10000 };
    char *big = ONE_NEW_N(cx->scratch, char, SIZE);
    memset(big, 'x', SIZE);
    if (!is_named(cx, sv_make(big, SIZE), one_printf(cx->scratch, "$s%d%.*s", SIZE, SIZE, big))) return false;
    memset(big, 0xC3, SIZE);
    if (!is_named(cx, sv_make(big, SIZE), NULL)) return false;
    SymM *m = sym_begin(cx);
    for (int round = 0; round < 2; round++)
        for (int i = 0; i < COUNT; i++) sym_put_ident(m, sv_from_cstr(one_printf(cx->scratch, "n%d_", i)));
    const char *text = sym_end(m);
    /* the last one is substitution number 9999: 26 have a letter, the others a number that starts at none */
    const char *last = one_printf(cx->scratch, "A%d_", COUNT - 1 - 27);
    if (text && strlen(text) > strlen(last) && !strcmp(text + strlen(text) - strlen(last), last)) return true;
    printf("the name of %d names ends in %s, not in %s\n", COUNT, text ? text + strlen(text) - strlen(last) : "nothing", last);
    return false;
}

/* `S2i1M2ErOIegydzo_` is the form of (Int) throws(Er) -> Int for an enum Er without payload; the same without the Int. */
static bool trivial_error(OneCx *cx) {
    const IrSlotTy error = {.ty = ty_tuple(cx, NULL, 0), .conv = IR_OUT_TRIVIAL};
    const IrSig sig = {.error = &error, .rep = IR_REP_THICK};
    SymM *m = sym_begin(cx);
    sym_put_lowered(m, &sig, NULL);
    const char *ours = sym_end(m);
    if (ours && !strcmp(ours, "$sytIegzo_")) return true;
    printf("a function with a trivial error: %s\n", ours ? ours : "none");
    return false;
}

int text_main(void) {
    tree_reset();
    OneCx *cx = one_test_cx("M");
    uint32_t wrong = 0;
    for (size_t i = 0; i < sizeof(kRows) / sizeof(*kRows); i++)
        wrong += !is_named(cx, sv_make(kRows[i].name, kRows[i].len), kRows[i].symbol);
    wrong += !long_names(cx);
    wrong += !trivial_error(cx);
    one_test_cx_free(cx);
    printf("%zu names as text: %u wrong\n", sizeof(kRows) / sizeof(*kRows) + 2u, wrong);
    return wrong ? 1 : 0;
}
