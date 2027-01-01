/*
 * bridge.c: sends the types of stock symbols through sym_rt_type and has the mangler of the records name them.
 *
 *     bridge [-n examples] [-f facts] tree...               output of swift-demangle -expand
 *
 * names.c has shown that sym_*.c writes these types as the stock compiler does, so its text is what counts here. The
 * test fails if a type cannot be turned into a record. Where rt_mangle.c refuses a record or writes another name, that
 * is listed: these are its own faults, unless the record is wrong. "without data": types from C headers, which a symbol
 * does not describe, opaque types, whose constraints it does not show, and dynamic Self, for which there is no record.
 */
#include "sym_rt.h"
#include "tests.h"
#include "tree.h"

#include <stdio.h>
#include <stdlib.h>

typedef enum Verdict { V_EQUAL = 0, V_WRONG, V_REFUSED, V_NO_RECORD, V_NO_DATA, V_COUNT } Verdict;
static const char *const kVerdicts[V_COUNT] = {"equal", "different", "refused", "no record", "without data"};

typedef struct Reason { const char *text; uint32_t count; } Reason;

typedef struct Run {
    Arena *arena;                   /* of the whole run */
    uint32_t examples, sum[V_COUNT];
    ONE_VEC(Reason) refusals;
    OneCx *cx;
    RtEmit rt;                      /* of the file at hand */
    SymMap seen;
} Run;

static const char *plain_name(OneCx *cx, const Ty *t) {
    SymM *m = sym_begin(cx);
    sym_put_type(m, t, NULL);
    const char *name = sym_end(m);
    return name ? name + 2 : NULL;
}

static uint32_t note_refusal(Run *r, const char *text) {
    /* without the names in it */
    char *plain = arena_copy_cstr(r->arena, text), *to = plain;
    bool quoted = false;
    for (const char *p = plain; *p; p++) {
        if (*p == '\'') quoted = !quoted;
        else if (!quoted) *to++ = *p;
    }
    *to = '\0';
    for (uint32_t i = 0; i < r->refusals.count; i++)
        if (!strcmp(r->refusals.items[i].text, plain)) return ++r->refusals.items[i].count;
    *ONE_PUSH(r->arena, &r->refusals) = (Reason){plain, 1};
    return 1;
}

static bool lacks_data(const Node *n) {
    if (is(n, "DynamicSelf") || is(n, "OpaqueReturnTypeOf") || (is(n, "Module") && !strncmp(n->text, "__C", 3))) return true;
    for (const Node *k = n->child; k; k = k->next)
        if (lacks_data(k)) return true;
    return false;
}

static void check_type(Run *r, const Ty *t, const Node *n) {
    OneCx *cx = r->cx;
    SymKey key = sym_key(t, NULL, 0, 1);
    if (sym_map_get(&r->seen, key) || (t->flags & (TY_HAS_LOWERED | TY_HAS_SELF)) || ty_is(t, TY_REF)) return;
    sym_map_put(cx->module->arena, &r->seen, key, t);
    const char *stock = plain_name(cx, t);
    if (!stock) return;
    const RtType *record = sym_rt_type(cx, t, NULL, NULL, 0);
    r->rt.error = NULL;
    const char *ours = record ? rt_mangled_type(&r->rt, record) : NULL;
    Verdict v = !record ? (lacks_data(n) ? V_NO_DATA : V_NO_RECORD) : !ours ? V_REFUSED : strcmp(ours, stock) ? V_WRONG : V_EQUAL;
    uint32_t shown = ++r->sum[v];
    if (v == V_REFUSED) shown = note_refusal(r, r->rt.error ? r->rt.error : "without a reason");
    if (v == V_EQUAL || v == V_NO_DATA || shown > r->examples) return;
    printf("%s: %s\n  %s\n  %s\n", kVerdicts[v], v == V_REFUSED ? r->rt.error : "", stock, ours ? ours : "-");
}

/* Asked again, the same question has the same answer. */
static void check_again(Run *r, const Ty *t) {
    if (sym_rt_type(r->cx, t, NULL, NULL, 0) ==
        sym_rt_type(r->cx, t, NULL, NULL, 0)) return;
    printf("two records of one type: %s\n", plain_name(r->cx, t));
    r->sum[V_NO_RECORD]++;
}

static void check_types_in(Run *r, const Node *n) {
    if (is(n, "Type")) {
        Conv c = {.cx = r->cx};
        const Ty *t = conv_type(&c, n);
        if (!c.skip && !c.guess && ty_known(t)) {
            check_type(r, t, n);
            if (!(t->flags & (TY_HAS_LOWERED | TY_HAS_SELF)) && !ty_is(t, TY_REF)) check_again(r, t);
        }
    }
    for (const Node *k = n->child; k; k = k->next) check_types_in(r, k);
}

static void check_file(Run *r, const char *facts, const char *path) {
    OneCx *cx = r->cx = one_test_cx("M");
    Arena *arena = cx->module->arena;
    Syms far = {0}, syms = {0};
    tree_reset();
    r->seen = (SymMap){0};
    r->rt = (RtEmit){.arena = arena};
    if (facts) tree_read(arena, read_file(arena, facts), &far);
    tree_read(arena, read_file(arena, path), &syms);
    conv_facts(cx, &far);
    conv_facts(cx, &syms);
    for (uint32_t i = 0; i < syms.v.count; i++) {
        if (!syms.v.items[i].root) continue;
        arena_reset(cx->scratch);
        conv_start(cx, syms.v.items[i].root);
        check_types_in(r, syms.v.items[i].root);
    }
    one_test_cx_free(cx);
}

int bridge_main(int argc, char **argv) {
    Arena arena;
    arena_init(&arena, 0);
    Run r = {.arena = &arena, .examples = 3};
    const char *facts = NULL;
    int at = 1;
    for (; at + 1 < argc && argv[at][0] == '-'; at += 2) {
        if (argv[at][1] == 'n') r.examples = (uint32_t)atoi(argv[at + 1]);
        if (argv[at][1] == 'f') facts = argv[at + 1];
    }
    for (int i = at; i < argc; i++) check_file(&r, facts, argv[i]);
    printf("types as records:");
    for (int v = 0; v < V_COUNT; v++) printf(" %u %s%s", r.sum[v], kVerdicts[v], v + 1 < V_COUNT ? "," : "\n");
    for (uint32_t i = 0; i < r.refusals.count; i++)
        printf("  refused %u: %s\n", r.refusals.items[i].count, r.refusals.items[i].text);
    arena_free(&arena);
    return r.sum[V_NO_RECORD] ? 1 : 0;
}
