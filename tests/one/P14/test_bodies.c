/*
 * test_bodies.c: signatures of closures and local functions with their captures, against probe/d_capt.sig; and what is
 * made from signatures and values: tl_sig_applied, tl_same_abi, tl_parts, tl_layout_type.
 */
#include "probe.h"
#include "sil_text.h"
#include "tt.h"
#include "tl_priv.h"

typedef struct Run { OneCx *cx; uint32_t checks, failed; } Run;

static bool check(Run *r, bool ok, const char *what) {
    r->checks++;
    if (!ok) printf("FAILED %s\n", what), r->failed++;
    return ok;
}

/* `kinds`: one letter for each capture, in the order of the parameters of the function `types` of bodies.swift. */
typedef struct Case { const char *closure, *types, *kinds; } Case;
static const Case cases[] = {
    {"closure #1 in Cls.m()", "weakSelf", "w"},
    {"closure #2 in Cls.m()", "strongSelf", "o"},
    {"closure #3 in Cls.m()", "strongSelf", "v"},
    {"closure #4 in Cls.m()", "strongSelf", "u"},
    {"closure #1 in c1(_:_:_:_:)", "c1", "vvvv"},
    {"closure #1 in c3()", "c3", "bbv"},
    {"closure #1 in c4()", "c3", "aav"},
    {"closure #1 in c5<A>(_:_:)", "c5", "vv"},
    {"closure #1 in c6<A>(_:)", "c6", "bv"},
    {"closure #2 in c6<A>(_:)", "c6", "av"},
    {"closure #1 in c7(_:_:)", "c7", "v"},
    {"closure #2 in c7(_:_:)", "c7n", "v"},
    {"closure #1 in c8(_:_:)", "c8", "aa"},
    {"l1 #1 () in c9()", "l1", ""},
    {"l2 #1 (_:) in c9()", "l2", ""},
    {"l3 #1 () in c9()", "l3", "v"},
    {"l4 #1 () in c9()", "l4", "b"},
    {"closure #1 in c12<A>(_:)", "c12", "v"},
    {"closure #1 in c13()", "c13", "vvv"},
    {"closure #1 in c14(_:)", "c14", "v"},
    {"closure #1 in c15()", "c15a", ""},
    {"closure #2 in c15()", "c15b", ""},
    {"closure #3 in c15()", "c15c", ""},
    {"loc #1 <A><A1>(_:) in c16<A>(_:)", "loc", "v"},
    {"closure #2 in c18()", "c18", ""},
    {"closure #1 in c19(_:)", "c19", "a"},
    {"closure #1 in Act.m()", "act", "s"},
    {"implicit closure #1 in c22(_:_:)", "c22", "vv"},
    {"closure #1 in SS.m()", "ss", "v"},
    {"closure #1 in SS.mm()", "ss", "a"},
    {"closure #1 in c23()", "c23", "vb"},
    {"getter of q #1 in c24()", "getter", "b"},
    {"setter of q #1 in c24()", "setter", "b"},
};

static TtCaptureKind kind_of(char c) {
    switch (c) {
    case 'b': return TT_CAP_BOX;
    case 'a': return TT_CAP_ADDRESS;
    case 'w': return TT_CAP_WEAK;
    case 'o': return TT_CAP_UNOWNED;
    case 'u': return TT_CAP_UNMANAGED;
    default: return TT_CAP_VALUE;            /* 's': self of an actor */
    }
}

/* A box is any object here: "{ var Int }" and "<τ_0_0> { var τ_0_0 } <T>" are Builtin.NativeObject. */
static const char *without_boxes(Arena *a, const char *s) {
    static const char generic[] = "<τ_0_0> { var τ_0_0 } <T>";
    OneText out = {.arena = a};
    while (*s) {
        if (!strncmp(s, generic, sizeof generic - 1)) s += sizeof generic - 1;
        else if (!strncmp(s, "{ var ", 6)) s = strchr(s, '}') + 1;
        else {
            one_text(&out, "%c", *s++);
            continue;
        }
        one_text(&out, "Builtin.NativeObject");
    }
    return out.count ? one_printf(a, "%.*s", (int)out.count, out.items) : "";
}

static const char *stock_line(OneCx *cx, char *text, const char *name) {
    size_t length = strlen(name);
    for (char *line = text; line; line = strchr(line, '\n')) {
        if (*line == '\n') line++;
        if (strncmp(line, name, length) || line[length] != '\t') continue;
        const char *type = strchr(line + length + 1, '\t');
        size_t size = strcspn(type + 1, "\n");
        return stock_text(cx->arena, without_boxes(cx->arena, one_printf(cx->arena, "%.*s", (int)size, type + 1)));
    }
    return NULL;
}

static const Dcl *function(OneCx *cx, const char *name) {
    DclList found = {0};
    const Dcl *generic = dcl_find_type(cx, "M", "G");
    if (!strcmp(name, "loc")) return dcl_lookup(cx, generic, sv_from_cstr(name), &found) && found.count ? found.items[0] : NULL;
    DclList top;
    if (!dcl_top_level(cx, 0, &top)) return NULL;
    for (uint32_t i = 0; i < top.count; i++) if (sv_eq_cstr(top.items[i]->name, name)) return top.items[i];
    return NULL;
}

/* A closure type comes out of a function as one that escapes, but only the captures matter here. */
static const Ty *closure_type(OneCx *cx, const char *name, const GenSig **sig) {
    const Dcl *d = function(cx, name);
    if (!d || !dcl_sig(cx, d, sig)) return ty_unknown(cx);
    const Ty *t = dcl_type(cx, d);
    return ty_is(t, TY_FUNC) ? t->as.func.result : ty_unknown(cx);
}

static const IrSig *closure_sig(OneCx *cx, const Case *c) {
    const DclParam *params;
    uint32_t count;
    TtCapture captures[8] = {0};
    static const Dcl self = {.kind = DCL_PARAM, .sub = UINT32_MAX};
    TtBody body = {.captures = captures, .capture_count = (uint32_t)strlen(c->kinds)};
    body.type = closure_type(cx, c->types, &body.sig);
    const Dcl *d = function(cx, c->types);
    if (!d || !dcl_params(cx, d, &params, &count) || count != body.capture_count) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        captures[i] = (TtCapture){.kind = kind_of(c->kinds[i]), .type = params[i].type};
        if (params[i].variadic) captures[i].type = tl_array_of(cx, params[i].type);
        if (c->kinds[i] != 's') continue;
        captures[i].var = &self;
        captures[i].is_actor = true;             /* there is no body around it to say so */
        body.iso.kind = DCL_ISO_SELF;
    }
    return tl_sig_of_body(cx, &body);
}

static void closures(Run *r, const char *folder) {
    OneCx *cx = r->cx;
    size_t length;
    char *text = read_file(cx->arena, one_printf(cx->arena, "%s/probe/d_capt.sig", folder), &length);
    if (!check(r, text != NULL, "d_capt.sig")) return;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const char *want = stock_line(cx, text, cases[i].closure);
        const IrSig *sig = closure_sig(cx, &cases[i]);
        const char *got = sig ? sil_text(cx, sig) : "not known";
        if (!check(r, want && !strcmp(want, got), cases[i].closure)) printf("    got  %s\n    want %s\n", got, want ? want : "-");
        if (!sig) continue;
        const IrSig *value = tl_sig_applied(cx, sig, (uint32_t)strlen(cases[i].kinds));
        const GenSig *in;
        const Ty *type = closure_type(cx, cases[i].types, &in);
        const IrSig *plain = in ? NULL : tl_sig_of_value(cx, type, tl_exact());
        /* `@Sendable` is part of the type of the body as well. */
        if (plain) check(r, value == plain, one_printf(cx->arena, "the value of %s", cases[i].closure));
    }
}

/* The patterns of one function type have signatures that cannot stand for each other. */
static void patterns(Run *r) {
    OneCx *cx = r->cx;
    static const char *const names[] = {"exact", "oneT", "bothT"};
    static const char *const want[] = {
        "@convention(thick) (Int, @guaranteed String) -> @owned String",
        "@convention(thick) (@in_guaranteed Int, @guaranteed String) -> @owned String",
        "@convention(thick) (@in_guaranteed Int, @in_guaranteed String) -> @out String",
        "@convention(thick) (@in_guaranteed Int, @in_guaranteed String) -> @out String",
    };
    const GenSig *none;
    const Ty *t = closure_type(cx, "exact", &none);
    const IrSig *sigs[4];
    for (uint32_t i = 0; i < 4; i++) {
        TlPattern p = tl_opaque();
        if (i < 3) p = (TlPattern){closure_type(cx, names[i], &none), NULL, false};
        if (i < 3) p.sig = none;
        sigs[i] = tl_sig_of_value(cx, t, p);
        if (!check(r, sigs[i] != NULL, "a function value")) return;
        const char *got = sil_text(cx, sigs[i]), *paren = strchr(got, '(');
        check(r, paren && !strcmp(paren, strchr(want[i] + 12, '(')), got);
    }
    check(r, tl_same_abi(cx, sigs[2], sigs[3]), "two type parameters are as opaque as can be");
    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t k = 0; k < 3; k++) check(r, tl_same_abi(cx, sigs[i], sigs[k]) == (i == k), "tl_same_abi");
    }
}

static const Ty *param_type(OneCx *cx, const char *func, uint32_t index) {
    const DclParam *params;
    uint32_t count;
    const Dcl *d = function(cx, func);
    return d && dcl_params(cx, d, &params, &count) && index < count ? params[index].type : ty_unknown(cx);
}

/* The payloads of the cases, as code holds them. */
static void payloads(Run *r) {
    OneCx *cx = r->cx;
    check(r, tl_class(cx, param_type(cx, "payloads", 0), NULL).trivial, "Optional of a struct with one Int is trivial");
    check(r, !tl_class(cx, param_type(cx, "payloads", 4), NULL).trivial, "Optional of a struct with a String is not");
    const Ty *empty = param_type(cx, "payloads", 1), *func = param_type(cx, "payloads", 2), *pays = param_type(cx, "payloads", 3);
    DclList cases;
    if (!check(r, ty_known(empty) && ty_known(func) && ty_known(pays), "the types of payloads()")) return;
    if (!check(r, dcl_cases(cx, ty_decl(func), &cases) && cases.count == 2, "the cases of Optional")) return;
    TlPattern some = tl_of_stored(cx, cases.items[1]);
    check(r, tl_is_opaque(cx, some), "the payload of some is opaque");
    const Ty *unit = ty_wrapped(cx, empty), *plain = ty_wrapped(cx, func);
    check(r, tl_lower(cx, unit, some) == unit, "() as payload");
    if (!check(r, dcl_cases(cx, ty_decl(pays), &cases) && cases.count == 3, "the cases of Pays")) return;
    const Ty *lowered = tl_lower(cx, plain, tl_of_stored(cx, cases.items[0]));
    check(r, lowered == tl_lower(cx, plain, tl_opaque()), "a function as T");
    check(r, lowered != tl_lower(cx, plain, tl_exact()), "a function as T is not the plain one");
    TyElem two[] = {{.type = plain}, {.type = param_type(cx, "c3", 1)}};
    const Ty *both = tl_lower(cx, ty_tuple(cx, two, 2), tl_of_stored(cx, cases.items[1]));
    check(r, ty_is(both, TY_TUPLE) && both->as.tuple.elems[0].type == lowered, "a payload of two values");
}

static void parts_and_layouts(Run *r) {
    OneCx *cx = r->cx;
    const Ty *tuple = tl_lower(cx, param_type(cx, "c13", 0), tl_exact());
    const Ty *const *parts;
    uint32_t count;
    bool ok = tl_parts(cx, tuple, NULL, &parts, &count);
    check(r, ok && count == 2 && parts[1] == tuple->as.tuple.elems[1].type, "the parts of a tuple");
    ok = tl_parts(cx, param_type(cx, "ss", 0), NULL, &parts, &count);
    check(r, ok && count == 1 && sv_eq_cstr(ty_decl(parts[0])->name, "String"), "the parts of a struct");
    ok = tl_parts(cx, param_type(cx, "strongSelf", 0), NULL, &parts, &count);
    check(r, !ok || !count, "an object is not taken apart");
    const Ty *func = tl_lower(cx, param_type(cx, "c7", 0), tl_exact()), *formal = tl_layout_type(cx, func);
    check(r, ty_is(func, TY_LFUNC) && ty_is(formal, TY_FUNC), "the formal type of a lowered function");
    check(r, tl_layout_type(cx, tuple) == tuple, "a type without functions stays");
}

int main(int argc, char **argv) {
    const char *folder = argc > 1 ? argv[1] : "tests/one/P14";
    Run r = {.cx = one_test_cx("M")};
    if (!open_probe(r.cx, folder, "bodies")) return 1;
    closures(&r, folder);
    patterns(&r);
    payloads(&r);
    parts_and_layouts(&r);
    printf("%s bodies: %u checks, %u failed\n", r.failed || !r.checks ? "FAIL" : "PASS", r.checks, r.failed);
    one_test_cx_free(r.cx);
    return r.failed || !r.checks;
}
