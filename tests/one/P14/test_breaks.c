/*
 * test_breaks.c: types and signatures that are hard on purpose: types without an end, packs that are filled in, the
 * builtin types, blocks on the stack, C values in registers; and whether the time grows with the input only.
 *
 *     test_breaks [folder]
 *     test_breaks <folder> speed <n>       a source of about n lines, and how long its signatures take
 */
#include "one_abi.h"
#include "probe.h"
#include "sil_text.h"
#include "tl_priv.h"

#include <stdlib.h>
#include <time.h>

typedef struct Run { OneCx *cx; uint32_t checks, failed; } Run;

static bool check(Run *r, bool ok, const char *what) {
    r->checks++;
    if (!ok) printf("FAILED %s\n", what), r->failed++;
    return ok;
}

static const Dcl *function(OneCx *cx, const char *name) {
    DclList top;
    if (!dcl_top_level(cx, 0, &top)) return NULL;
    for (uint32_t i = 0; i < top.count; i++) if (sv_eq_cstr(top.items[i]->name, name)) return top.items[i];
    return NULL;
}

/* The type of a parameter of a function of the probe, with its signature. */
static TlPattern param_of(OneCx *cx, const char *name, uint32_t index) {
    const Dcl *d = function(cx, name);
    return d ? tl_param(cx, tl_of_decl(cx, d), index) : (TlPattern){ty_unknown(cx), NULL, false};
}

/* ---- Types without an end ---- */

static void endless(Run *r) {
    static const char *const names[] = {"Grow<Int>", "Twice<Int>", "Turn<Int, Int>", "Round", "Growing<Int>"};
    static const char *const fine[] = {"Shrink", "List", "Row", "Pair"};
    for (uint32_t i = 0; i < 9; i++) {
        const Ty *t = param_of(r->cx, "types", i).orig;
        const char *name = i < 5 ? names[i] : fine[i - 5];
        if (!check(r, ty_known(t), one_printf(r->cx->arena, "the type %s", name))) continue;
        TlClass k = tl_class(r->cx, t, NULL);
        check(r, k.known == (i >= 5), one_printf(r->cx->arena, "whether the class of %s is known", name));
        if (i >= 5) check(r, !k.address_only && k.trivial == (i >= 7), one_printf(r->cx->arena, "the class of %s", name));
        else check(r, !tl_info(r->cx, t, NULL)->is.known, one_printf(r->cx->arena, "%s has no size", name));
    }
    /* Deep, but with an end. */
    const Dcl *box = dcl_find_type(r->cx, "M", "Box");
    const Ty *t = ty_wrapped(r->cx, ty_optional(r->cx, param_of(r->cx, "types", 5).orig));
    for (uint32_t i = 0; box && i < 1000; i++) t = ty_nominal(r->cx, box, &t, 1);
    check(r, tl_class(r->cx, t, NULL).known && !tl_class(r->cx, t, NULL).trivial, "a thousand boxes");
    /* Written out this one would have 2 to the power of 200 parts. */
    const Dcl *pair = dcl_find_type(r->cx, "M", "Pair");
    t = param_of(r->cx, "types", 5).orig;
    for (uint32_t i = 0; pair && i < 200; i++) {
        const Ty *twice[2] = {t, t};
        t = ty_nominal(r->cx, pair, twice, 2);
    }
    check(r, tl_class(r->cx, t, NULL).known && !tl_class(r->cx, t, NULL).trivial, "pairs of pairs");
    /* The stock compiler gives it the 8 bytes of its raw value: anything but 8 or "not known" is wrong. */
    const Ty *raw = param_of(r->cx, "raw", 0).orig;
    const TlInfo *info = tl_info(r->cx, raw, NULL);
    check(r, ty_known(raw) && (!info->fixed || info->size == 8), "an @objc enum of Swift");
    const TlEnum *cases = tl_enum(r->cx, raw, NULL);
    check(r, cases && cases->open && cases->cases[1].bit_count == 1 && cases->cases[1].bits->value == 5, "the cases of an @objc enum of Swift");
}

/* ---- Builtin types and blocks ---- */

/* As fields of a struct in a program of the stock compiler: size, stride, alignment, extra values. */
typedef struct Sized { const char *name; uint32_t size, stride, align; uint64_t extra; } Sized;
static const Sized sized[] = {
#include "probe/builtins.inc"
};

static void check_size(Run *r, const Ty *t, const Sized *want) {
    const TlInfo *info = tl_info(r->cx, t, NULL);
    bool ok = info->is.known && info->fixed && info->size == want->size && info->stride == want->stride &&
              info->align == want->align && info->extra_inhabitants == want->extra;
    check(r, ok, one_printf(r->cx->arena, "%s: %u %u %u, %llu extra values", want->name, info->size, info->stride, info->align,
                            (unsigned long long)info->extra_inhabitants));
}

static void builtins(Run *r) {
    static const char *const odd[] = {"Vec", "Vecx", "Vec4", "Vec4x", "VecxInt8", "Vec4xInt", "Vec0xInt8", "Vec4xString",
                                      "Int", "Int0", "Intx", "Int99999999999999999999", "FPIEEE", "Vec99999999999xInt8", ""};
    for (size_t i = 0; i < sizeof sized / sizeof *sized; i++) check_size(r, ty_builtin(r->cx, sized[i].name), &sized[i]);
    for (size_t i = 0; i < sizeof odd / sizeof *odd; i++) {
        const TlInfo *info = tl_info(r->cx, ty_builtin(r->cx, odd[i]), NULL);
        check(r, !info->is.known, one_printf(r->cx->arena, "Builtin.%s has no size", odd[i]));
    }
}

static void blocks(Run *r) {
    static const struct { const char *held; Sized want; } cases[] = {
        {"Int8", {"a block with Int8", 33, 40, 8, 0}},
        {"Int64", {"a block with Int64", 40, 40, 8, 0}},
        {"NativeObject", {"a block with an object", 40, 40, 8, 0}},
        {"Vec4xFPIEEE32", {"a block with a vector", 48, 48, 8, 0}},
        {"Int128", {"a block with Int128", 48, 48, 16, 0}},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const Ty *t = ty_block_storage(r->cx, ty_builtin(r->cx, cases[i].held));
        check_size(r, t, &cases[i].want);
        check(r, !tl_info(r->cx, t, NULL)->takable, "a block is not moved by its bits");
    }
    check(r, !tl_info(r->cx, ty_block_storage(r->cx, ty_builtin(r->cx, "Nothing")), NULL)->is.known, "a block with something unknown");
}

/* ---- Packs ---- */

/* packs.txt: closure, function that it is passed to, and the type it has there, or `-` if that cannot be told. */
static void pack_line(Run *r, char *line) {
    OneCx *cx = r->cx;
    char *callee = strchr(line, '\t'), *want = callee ? strchr(callee + 1, '\t') : NULL;
    if (!want || *line == '#') return;
    *callee++ = '\0';
    *want++ = '\0';
    const TlPattern value = param_of(cx, line, 0);
    const IrSig *sig = tl_sig_of_value(cx, value.orig, param_of(cx, callee, 0));
    const char *got = sig ? strchr(sil_text(cx, sig), '(') : "-", *stock = stock_text(cx->arena, want);
    if (!check(r, ty_known(value.orig) && !strcmp(got, stock), one_printf(cx->arena, "%s for %s", line, callee))) {
        printf("    got  %s\n    want %s\n", got, want);
    }
}

static void packs(Run *r, const char *folder) {
    size_t length;
    char *text = read_file(r->cx->arena, one_printf(r->cx->arena, "%s/probe/packs.txt", folder), &length);
    if (!check(r, text != NULL, "packs.txt")) return;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        pack_line(r, line);
    }
}

/* ---- C values in registers ---- */

static const char *slot_text(OneCx *cx, const AbiForeignSlot *s) {
    static const char *const kinds[] = {"auto", "signed", "unsigned", "record"};
    if (s->kind != ABI_F_HOMOGENEOUS) return kinds[s->kind];
    return one_printf(cx->arena, "%s%u x %u", s->members[0].cls == ABI_VECTOR ? "v" : "f", s->members[0].size, s->member_count);
}

/* registers.txt: function of the module Imported, how its argument and its result travel, as the declaration in the
 * LLVM IR of the stock compiler tells. */
static void register_line(Run *r, char *line) {
    OneCx *cx = r->cx;
    char *want = strchr(line, '\t');
    if (!want || *line == '#') return;
    *want++ = '\0';
    const Dcl *d = dcl_find(cx, "Imported", NULL, line, NULL);
    const IrSig *sig = d ? tl_sig_of(cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_SELF, .foreign = true}) : NULL;
    static const AbiForeignSlot plain;
    const AbiForeignSlot *param = sig && sig->foreign ? &sig->foreign->params[0] : &plain;
    const AbiForeignSlot *result = sig && sig->foreign ? &sig->foreign->result : &plain;
    const char *got = !sig ? "-" : slot_text(cx, param);
    if (sig && strcmp(got, slot_text(cx, result)) != 0) got = one_printf(cx->arena, "%s, but the result %s", got, slot_text(cx, result));
    if (!check(r, d && !strcmp(got, want), line)) printf("    got  %s\n    want %s\n", got, want);
}

static void registers(Run *r, const char *folder) {
    size_t length;
    char *text = read_file(r->cx->arena, one_printf(r->cx->arena, "%s/probe/registers.txt", folder), &length);
    if (!check(r, text != NULL, "registers.txt")) return;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        register_line(r, line);
    }
}

static void accessor_results(Run *r) {
    const Dcl *box = dcl_find_type(r->cx, "M", "Access");
    if (!check(r, box != NULL, "accessor owner")) return;
    static const struct { const char *name; DclAcc acc; IrConv conv; const char *result; } cases[] = {
        {"direct", DCL_BORROW, IR_OUT_GUARANTEED, " -> @guaranteed "},
        {"indirect", DCL_BORROW, IR_OUT_GUARANTEED_ADDRESS, " -> @guaranteed_address "},
        {"indirect", DCL_MUTATE, IR_OUT_INOUT, " -> @inout "},
    };
    for (uint32_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        DclList fields;
        if (!check(r, dcl_lookup(r->cx, box, sv_from_cstr(cases[i].name), &fields) && fields.count == 1,
                   cases[i].name)) continue;
        const Dcl *acc = dcl_accessor(r->cx, fields.items[0], cases[i].acc);
        const IrSig *sig = acc ? tl_sig_of(r->cx, (TlFuncRef){.decl = acc, .entry = TL_ENTRY_SELF}) : NULL;
        if (!check(r, sig && sig->result_count == 1 && sig->results[0].conv == cases[i].conv,
                   cases[i].result)) continue;
        const char *text = sil_text(r->cx, sig);
        check(r, strstr(text, cases[i].result) != NULL, text);
    }
}

/* ---- Speed ---- */

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

/* One wide struct, one wide enum, one wide tuple, one wide function, and many small ones. */
static char *big_source(Arena *a, uint32_t n) {
    OneText out = {.arena = a};
    one_text(&out, "class Cls {}\nstruct Box<T> { var v: T }\nstruct Wide {\n");
    for (uint32_t i = 0; i < n; i++) one_text(&out, "  var f%u: %s\n", i, i % 3 ? "Int" : "Cls");
    one_text(&out, "}\nenum Many {\n");
    for (uint32_t i = 0; i < n; i++) one_text(&out, i % 2 ? "  case c%u\n" : "  case c%u(Box<Int>)\n", i);
    one_text(&out, "}\nfunc tuple(_ t: (");
    for (uint32_t i = 0; i < n; i++) one_text(&out, "%sInt", i ? ", " : "");
    one_text(&out, ")) {}\nfunc many(");
    for (uint32_t i = 0; i < n; i++) one_text(&out, "%s_ a%u: %s", i ? ", " : "", i, i % 2 ? "Cls" : "(Int, String)");
    one_text(&out, ") {}\nfunc big(_ a: Wide, _ b: Many) -> Wide? { nil }\n");
    for (uint32_t i = 0; i < n; i++) {
        one_text(&out, "struct S%u { var a: Cls; var b: Box<S%u>?; func m<T>(_ x: T, _ f: (T, S%u) -> Box<T>) -> (T, Int) }\n", i,
                 i ? i - 1 : n, i);
    }
    one_text(&out, "struct S%u {}\n", n);
    return out.items;
}

static bool open_text(OneCx *cx, const char *folder, char *text) {
    size_t length;
    const char *why;
    ParseResult result;
    char *prelude = read_file(cx->module->arena, one_printf(cx->arena, "%s/prelude.swift", folder), &length);
    if (!prelude || !dcl_add_prelude(cx, prelude, length, &why)) return false;
    *cx->source = *parse_source_file(cx->module->arena, text, (uint32_t)strlen(text), &result);
    if (!result.ok) printf("line %u: %s\n", result.first_error.loc.line, result.first_error.msg);
    return result.ok && dcl_add_source(cx, cx->source, 0);
}

static uint32_t all_signatures(OneCx *cx, const Dcl *in) {
    DclList list;
    uint32_t known = 0;
    if (in ? !dcl_members(cx, in, &list) : !dcl_top_level(cx, 0, &list)) return 0;
    for (uint32_t i = 0; i < list.count; i++) {
        const Dcl *d = list.items[i];
        if (dcl_is_type(d)) known += all_signatures(cx, d);
        if (d->kind != DCL_FUNC && d->kind != DCL_CASE) continue;
        known += tl_sig_of(cx, (TlFuncRef){.decl = d, .entry = d->kind == DCL_CASE ? TL_ENTRY_CASE : TL_ENTRY_SELF}) != NULL;
    }
    return known;
}

static bool speed(const char *folder, uint32_t n) {
    OneCx *cx = one_test_cx("M");
    char *text = big_source(cx->module->arena, n);
    double start = now();
    if (!open_text(cx, folder, text)) return false;
    double opened = now();
    uint32_t known = all_signatures(cx, NULL);
    double signatures = now();
    uint32_t again = all_signatures(cx, NULL);
    double second = now();
    DclList fields;
    uint32_t placed = 0, offset;
    const Dcl *wide = dcl_find_type(cx, "M", "Wide"), *many = dcl_find_type(cx, "M", "Many");
    const Ty *t = ty_nominal(cx, wide, NULL, 0), *tuple = tl_lower(cx, param_of(cx, "tuple", 0).orig, tl_exact());
    if (!dcl_fields(cx, wide, &fields)) return false;
    double from = now();
    for (uint32_t i = 0; i < fields.count; i++) placed += tl_field_offset(cx, t, fields.items[i], 0, NULL, &offset);
    double by_field = now();
    for (uint32_t i = 0; i < n; i++) placed += tl_field_offset(cx, tuple, NULL, i, NULL, &offset);
    double by_index = now();
    const TlEnum *e = tl_enum(cx, ty_nominal(cx, many, NULL, 0), NULL);
    double cases = now();
    printf("n %u: opened %.1f ms; %u of %u signatures %.1f ms, again %.1f ms; %u of %u offsets %.1f + %.1f ms; %u cases %.1f ms\n", n,
           opened - start, known, again, signatures - opened, second - signatures, placed, fields.count + n, by_field - from,
           by_index - by_field, e ? e->case_count : 0, cases - by_index);
    one_test_cx_free(cx);
    return true;
}

int main(int argc, char **argv) {
    const char *folder = argc > 1 ? argv[1] : "tests/one/P14";
    if (argc > 3 && !strcmp(argv[2], "speed")) return speed(folder, (uint32_t)atoi(argv[3])) ? 0 : 1;
    Run r = {.cx = one_test_cx("M")};
    if (!open_probe(r.cx, folder, "breaks")) return 1;
    endless(&r);
    builtins(&r);
    blocks(&r);
    packs(&r, folder);
    registers(&r, folder);
    accessor_results(&r);
    printf("%s breaks: %u checks, %u failed\n", r.failed || !r.checks ? "FAIL" : "PASS", r.checks, r.failed);
    one_test_cx_free(r.cx);
    return r.failed || !r.checks;
}
