/*
 * test_large.c: large input. Prints how long things take and fails if four times as much takes far more than sixteen
 * times as long.
 */
#include "check.h"
#include "world.h"
#include <time.h>

static OneCx *cx;

static char *read_file(const char *folder, const char *name) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *text = calloc((size_t)n + 1, 1);
    if (text && fread(text, 1, (size_t)n, f) != (size_t)n) text[0] = 0;
    fclose(f);
    return text;
}

static double now(void) { return (double)clock() / CLOCKS_PER_SEC * 1e3; }

static const Ty *ty(const char *text) {
    const char *at = text, *why = NULL;
    const Ty *t = ty_parse(cx, &at, NULL, &why);
    CHECK(t && ty_known(t));
    return t ? t : ty_unknown(cx);
}
static const Dcl *proto(const char *name) { return dcl_find_type(cx, "M", name); }
static const Dcl *assoc(const char *of, const char *name) {
    DclList members;
    dcl_members(cx, proto(of), &members);
    for (uint32_t i = 0; i < members.count; i++)
        if (sv_eq_cstr(members.items[i]->name, name)) return members.items[i];
    return NULL;
}
static const Ty *param(uint32_t i) { return ty_param(cx, 0, i, false); }

static const GenSig *sig_of(const GenReq *reqs, uint32_t count, uint32_t params) {
    GenParam *p = ONE_NEW_N(cx->scratch, GenParam, params);
    return ty_sig(cx, &params, 1, p, reqs, count);
}

/* ---- One signature ---- */

typedef uint32_t Fill(GenReq *out, uint32_t n);

static uint32_t only_conform(GenReq *out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) out[i] = (GenReq){.kind = GEN_CONFORMS, .subject = param(i), .proto = proto("Q")};
    return n;
}

/* T0.A == T1, T1.A == T2, ... */
static uint32_t chain(GenReq *out, uint32_t n) {
    const Dcl *a = assoc("Q", "A");
    uint32_t count = only_conform(out, n);
    for (uint32_t i = 0; i + 1 < n; i++)
        out[count++] = (GenReq){.kind = GEN_SAME_TYPE, .subject = ty_assoc_raw(cx, param(i), a), .type = param(i + 1)};
    return count;
}

/* All A are one type, and every one conforms. */
static uint32_t all_one(GenReq *out, uint32_t n) {
    const Dcl *a = assoc("Q", "A");
    uint32_t count = only_conform(out, n);
    for (uint32_t i = 0; i + 1 < n; i++)
        out[count++] = (GenReq){.kind = GEN_SAME_TYPE, .subject = ty_assoc_raw(cx, param(i), a),
                                .type = ty_assoc_raw(cx, param(i + 1), a)};
    for (uint32_t i = 0; i < n; i++)
        out[count++] = (GenReq){.kind = GEN_CONFORMS, .subject = ty_assoc_raw(cx, param(i), a), .proto = proto("P")};
    return count;
}

static uint32_t concrete(GenReq *out, uint32_t n) {
    const Dcl *a = assoc("Q", "A");
    uint32_t count = only_conform(out, n);
    for (uint32_t i = 0; i < n; i++)
        out[count++] = (GenReq){.kind = GEN_SAME_TYPE, .subject = ty_assoc_raw(cx, param(i), a), .type = ty("Swift.Int")};
    return count;
}

static void time_sig(const char *what, Fill *fill, uint32_t n, uint32_t want) {
    double took[2];
    for (uint32_t k = 0; k < 2; k++, n *= 4, want *= 4) {
        GenReq *reqs = ONE_NEW_N(cx->scratch, GenReq, 4 * n);
        uint32_t count = fill(reqs, n);
        double from = now();
        const GenSig *s = sig_of(reqs, count, n);
        took[k] = now() - from;
        printf("%-14s %5u parameters, %5u requirements: %9.1f ms, %u stay\n", what, n, count, took[k], s ? s->req_count : 0);
        if (!CHECK(s != NULL)) return;
        CHECK(s->req_count + 4 > want && s->req_count <= want);
    }
    CHECK(took[1] < 40 * (took[0] + 2));
}

/* ---- Many signatures ---- */

static void time_many(void) {
    enum { MANY = 20000 };
    const Dcl *a = assoc("Q", "A");
    double from = now();
    const GenSig *last = NULL;
    for (uint32_t i = 0; i < MANY; i++) {
        const Ty *args[2] = {ty_integer(cx, (int64_t)i), ty("Swift.Int")};
        GenReq reqs[2] = {
            {.kind = GEN_CONFORMS, .subject = param(0), .proto = proto("Q")},
            {.kind = GEN_SAME_TYPE, .subject = ty_assoc_raw(cx, param(0), a),
             .type = ty_nominal(cx, dcl_find_type(cx, "Swift", "InlineArray"), args, 2)},
        };
        const GenSig *s = sig_of(reqs, 2, 2);
        if (!s || s == last) CHECK(!"another signature");
        last = s;
    }
    printf("%u signatures: %.1f ms\n", (unsigned)MANY, now() - from);
    CHECK(last && ty_reduce(cx, ty_assoc_raw(cx, param(0), a), last)->kind == TY_NOMINAL);
}

/* ---- Large types ---- */

static void time_types(void) {
    const char *at = "<$0_0 where $0_0: M.Q>", *why = NULL;
    const GenSig *sig = ty_parse_sig(cx, &at, &why);
    const Ty *with[1] = {ty("M.S")};
    const Substs *subs = sig ? ty_substs(cx, sig, with, NULL) : NULL;
    if (!CHECK(subs != NULL)) return;

    enum { WIDE = 20000 };
    TyElem *elems = ONE_NEW_N(cx->scratch, TyElem, WIDE);
    for (uint32_t i = 0; i < WIDE; i++) elems[i].type = i % 2 ? param(0) : ty_assoc(cx, param(0), assoc("Q", "A"), sig);
    double from = now();
    const Ty *wide = ty_subst(cx, ty_reduce(cx, ty_tuple(cx, elems, WIDE), sig), subs, NULL);
    printf("a tuple of %u: %.1f ms\n", (unsigned)WIDE, now() - from);
    CHECK(ty_is(wide, TY_TUPLE) && !(wide->flags & TY_HAS_PARAM));

    /* (T, T), (that, that), ...: few types, and very many places where they stand. */
    const Ty *both = param(0);
    for (uint32_t i = 0; i < 60; i++) {
        TyElem two[2] = {{.type = both}, {.type = both}};
        both = ty_tuple(cx, two, 2);
    }
    from = now();
    both = ty_subst(cx, ty_reduce(cx, both, sig), subs, NULL);
    printf("pairs of pairs: %.1f ms\n", now() - from);
    CHECK(ty_is(both, TY_TUPLE) && !(both->flags & TY_HAS_PARAM));
    const Conf *copyable = NULL;
    CHECK(ty_conforms(cx, both, dcl_known(cx, DCL_K_COPYABLE), NULL, &copyable) == TY_YES);
    printf("... and asked whether they are copyable: %.1f ms\n", now() - from);

    const Ty *deep = ty("M.S");
    for (uint32_t i = 0; i < 1000; i++) deep = ty_nominal(cx, dcl_find_type(cx, "M", "Box"), &deep, 1);
    from = now();
    const Conf *conf = NULL;
    CHECK(ty_conforms(cx, deep, proto("Q"), NULL, &conf) == TY_YES);
    const Ty *b = conf ? ty_witness_type(cx, conf, assoc("Q", "B"), NULL) : NULL;
    printf("a conformance through 1000 others: %.1f ms\n", now() - from);
    CHECK(b && ty_is(b, TY_NOMINAL));
}

/* ---- Many protocols ---- */

/* Each inherits the one before it. */
static char *chain_of_protocols(uint32_t n) {
    OneText t = {.arena = cx->arena};
    one_text(&t, "public protocol M0 { associatedtype A }\n");
    for (uint32_t i = 1; i < n; i++) one_text(&t, "public protocol M%u: M%u {}\n", i, i - 1);
    return t.items;
}

/* The last inherits all the others. */
static char *heir_of_protocols(uint32_t n) {
    OneText t = {.arena = cx->arena};
    for (uint32_t i = 0; i + 1 < n; i++) one_text(&t, "public protocol M%u {}\n", i);
    one_text(&t, "public protocol M%u: ", n - 1);
    for (uint32_t i = 0; i + 1 < n; i++) one_text(&t, "%sM%u", i ? ", " : "", i);
    one_text(&t, " {}\n");
    return t.items;
}

/* Each inherits one before it and has an associated type that conforms to another; every tenth has equal types. */
static char *many_protocols(uint32_t n) {
    OneText t = {.arena = cx->arena};
    one_text(&t, "public protocol M0 { associatedtype A0; associatedtype E }\n");
    for (uint32_t i = 1; i < n; i++) {
        one_text(&t, "public protocol M%u: M%u { associatedtype A%u: M%u", i, i / 2, i, i * 2 / 3);
        one_text(&t, i % 10 ? " }\n" : " where A%u.E == E }\n", i);
    }
    return t.items;
}

typedef char *Write(uint32_t n);

static double time_protocols(const char *what, Write *write, const char *library, uint32_t n) {
    cx = one_test_cx("M");
    if (!CHECK(world_open(cx, library, write(n)))) return 0;
    uint32_t told = 0;
    for (uint32_t i = 0; i < n; i++) {              /* reads the requirements, which is not what is timed */
        char name[16];
        const GenReq *reqs;
        uint32_t count;
        snprintf(name, sizeof name, "M%u", i);
        dcl_proto_reqs(cx, proto(name), &reqs, &count);
    }
    double from = now();
    for (uint32_t i = 0; i < n; i++) {
        char name[16];
        snprintf(name, sizeof name, "M%u", i);
        const GenReq r = {.kind = GEN_CONFORMS, .subject = param(0), .proto = proto(name)};
        told += ty_req_sig(cx, r.proto) && sig_of(&r, 1, 1);
    }
    double took = now() - from;
    printf("%s of %u protocols: %.1f ms\n", what, n, took);
    CHECK(told == n);
    one_test_cx_free(cx);
    return took;
}

int main(int argc, char **argv) {
    const char *folder = argc > 1 ? argv[1] : "tests/one/P02";
    char *library = read_file(folder, "library.swift"), *source = read_file(folder, "types.swift");
    cx = one_test_cx("M");
    if (CHECK(library && source) && CHECK(world_open(cx, library, source))) {
        time_sig("conformances", only_conform, 100, 100);
        time_sig("concrete", concrete, 25, 50);
        time_sig("a chain", chain, 25, 50);
        time_sig("all the same", all_one, 25, 50);
        time_many();
        time_types();
    }
    one_test_cx_free(cx);
    if (library) {
        double few = time_protocols("a net", many_protocols, library, 250);
        CHECK(time_protocols("a net", many_protocols, library, 1000) < 16 * (few + 2));
        time_protocols("a chain", chain_of_protocols, library, 50);
        time_protocols("a chain", chain_of_protocols, library, 100);
        time_protocols("a chain", chain_of_protocols, library, 200);
        time_protocols("an heir", heir_of_protocols, library, 500);
        time_protocols("an heir", heir_of_protocols, library, 1000);
    }
    free(library);
    free(source);
    return check_done("large");
}
