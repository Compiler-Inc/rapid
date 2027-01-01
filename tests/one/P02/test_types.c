/*
 * test_types.c: the text form of types, signatures, substitutions and conformances, and what ty.h answers about the
 * types of types.swift.
 */
#include "check.h"
#include "world.h"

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

/* ---- Short ways to write the questions ---- */

static const Ty *in(const char *text, const GenSig *sig) {
    const char *at = text, *why = "no reason";
    const Ty *t = ty_parse(cx, &at, sig, &why);
    if (t && !*at) return t;
    checks_failed++;
    fprintf(stderr, "cannot read %s: %s\n", text, t ? at : why);
    return ty_unknown(cx);
}
static const Ty *ty(const char *text) { return in(text, NULL); }

static const Dcl *decl(const char *name) {
    const Dcl *d = dcl_find_type(cx, "M", name);
    if (!d) d = dcl_find_type(cx, "Swift", name);
    if (!CHECK(d != NULL)) fprintf(stderr, "    no %s\n", name);
    return d;
}

static const GenSig *sig_of(const char *name) {
    DclList top;
    const GenSig *sig = NULL;
    dcl_top_level(cx, 0, &top);
    for (uint32_t i = 0; i < top.count; i++)
        if (sv_eq_cstr(top.items[i]->name, name)) CHECK(dcl_sig(cx, top.items[i], &sig));
    if (!CHECK(sig != NULL)) fprintf(stderr, "    no signature of %s\n", name);
    return sig;
}

static const Substs *subs(const char *text, const GenSig *of, const GenSig *around) {
    const char *at = text, *why = "no reason";
    const Substs *s = ty_parse_substs(cx, &at, of, around, &why);
    if (!CHECK(s && !*at)) fprintf(stderr, "    cannot read %s: %s\n", text, s ? at : why);
    return s;
}

static const char *conf_text(const Conf *c) {
    if (!c) return "none";
    OneText out = {.arena = cx->arena};
    ty_print_conf(&out, c);
    return out.items;
}
static const char *subs_text(const Substs *s) {
    if (!s) return "none";
    OneText out = {.arena = cx->arena};
    ty_print_substs(&out, s);
    return out.items;
}

static const Conf *conf(const char *type, const char *proto, const GenSig *sig) {
    const Conf *c = NULL;
    TyAnswer a = ty_conforms(cx, in(type, sig), decl(proto), sig, &c);
    return a == TY_YES ? c : NULL;
}
static TyAnswer conforms(const char *type, const char *proto, const GenSig *sig) {
    const Conf *c = NULL;
    return ty_conforms(cx, in(type, sig), decl(proto), sig, &c);
}

/* ---- Text ---- */

static void test_text(void) {
    static const char *const texts[] = {
        "Swift.Int", "()", "(Swift.Int, x: Swift.String)", "(x: Swift.Int, Swift.String)",
        "Swift.Optional<Swift.Int>", "Swift.Array<Swift.Array<Swift.Int>>", "Swift.Dictionary<Swift.String, Swift.Int>",
        "M.Outer<Swift.Int>.Inner<Swift.String>", "M.Outer<Swift.Int>.Plain", "Swift.String.Index",
        "Swift.InlineArray<4, Swift.Int>", "Swift.InlineArray<-4, Swift.Int>",
        "(Swift.Int) -> Swift.String", "() -> ()", "(inout Swift.Int, M.C) async throws -> ()",
        "((Swift.Int, Swift.Int)) -> (Swift.Int, Swift.Int)", "(@noescape (Swift.Int) -> ()) -> () -> ()",
        "@Sendable () -> ()", "@isolated(any) () async -> ()", "nonisolated(nonsending) () async -> ()",
        "@formal(c) (Swift.Int) -> Swift.Int", "@formal(block) () -> ()", "(@autoclosure () -> Swift.Bool) -> ()",
        "(sending M.C) -> ()", "(consuming M.Unique, borrowing M.Unique) -> ()", "(isolated M.Act) async -> ()",
        "() throws(M.S) -> ()", "(Swift.Int...) -> ()",
        "any M.P", "any M.P & M.Q", "any M.Bound", "AnyObject", "Any", "any M.C & M.Q", "any M.Prim<Swift.Int, Swift.String>",
        "any M.P & Swift.Sendable", "Swift.Optional<any M.P>",
        "Swift.Int.Type", "any M.P.Type", "(any M.P).Type", "any AnyObject.Type", "Swift.Int.Type.Type",
        "@thin Swift.Int.Type", "@thick M.C.Type", "@objc_metatype M.C.Type",
        "Builtin.Int64", "Builtin.RawPointer", "@opened(3, any M.P)", "@opened(3, any M.Q).[M.Q]A",
        "@dynamic_self M.C", "@sil_weak Swift.Optional<M.C>", "@sil_unowned M.C", "@sil_unmanaged M.C",
        "Pack{Swift.Int, Swift.String}", "Pack{}", "M.Many<Pack{}>", "M.Many<Pack{Swift.Int, M.C}>",
        "@block_storage Swift.Int", "@error_box M.S",
    };
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) {
        const Ty *t = ty(texts[i]);
        if (!ty_known(t)) continue;
        const char *again = ty_str(cx, t);
        if (ty(again) != t) CHECK_STR("another type", texts[i]);
        checks_run++;
        if (strcmp(again, texts[i])) fprintf(stderr, "    %s\n    is written %s\n", texts[i], again);
    }
    CHECK(ty("@escaping () -> ()") == ty("() -> ()"));
    CHECK(ty("any M.Q & M.P") == ty("any M.P & M.Q"));
    CHECK(ty("any M.P & M.P2") == ty("any M.P2"));
    CHECK(ty("(Swift.Int)") == ty("Swift.Int"));
}

static void test_bad_text(void) {
    static const char *const texts[] = {
        "", "Swift.", "Swift.Nothing", "M.Box", "M.Box<", "M.Box<Swift.Int", "M.Box<Swift.Int, Swift.Int>", "(Swift.Int",
        "$", "$0", "$0_", "Pack{", "any", "any M.S", "@opened(", "@opened(3)", "(Swift.Int) ->", "@what M.C",
        "Swift.Int.[M.Q]A", "Builtin.", "@element(1, Swift.Int)", "99999999999999999999",
    };
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) {
        const char *at = texts[i], *why = NULL;
        const Ty *t = ty_parse(cx, &at, NULL, &why);
        if (!CHECK((t && *at) || (!t && why))) fprintf(stderr, "    %s\n", texts[i]);
    }
}

/* ---- Substitution ---- */

static void check_subst(const char *type, const char *of, const char *with, const char *around, const char *want) {
    const GenSig *sig = sig_of(of), *outer = around ? sig_of(around) : NULL;
    const Substs *s = subs(with, sig, outer);
    if (s) CHECK_STR(ty_str(cx, ty_subst(cx, in(type, sig), s, outer)), want);
}

static void test_subst(void) {
    check_subst("$0_0.[M.Q]A", "two", "<M.S, Swift.Int>", NULL, "Swift.Int");
    check_subst("($0_0.[M.Q]B) -> $0_1", "two", "<M.S, Swift.Int>", NULL, "(Swift.String) -> Swift.Int");
    check_subst("$0_0.[M.Q]B", "two", "<M.Box<M.S>, Swift.Int>", NULL, "M.Box<Swift.String>");
    check_subst("$0_0.[M.Q]B", "two", "<M.F, Swift.Int>", NULL, "Swift.Array<Swift.Int>");
    check_subst("$0_0.[M.Q]B", "two", "<M.Box<$0_0>, $0_1>", "two", "M.Box<$0_0.[M.Q]B>");
    check_subst("$0_0.[Swift.Sequence]Element", "seq", "<Swift.Array<M.S>>", NULL, "M.S");
    check_subst("$0_0.[Swift.Collection]SubSequence", "seq", "<Swift.Array<M.S>>", NULL, "Swift.ArraySlice<M.S>");
    check_subst("$0_0.[Swift.Collection]Indices.[Swift.Sequence]Element", "seq", "<Swift.Array<M.S>>", NULL, "Swift.Int");
    check_subst("(repeat each $0_0)", "packs", "<Pack{M.S, M.F}>", NULL, "(M.S, M.F)");
    check_subst("(repeat Swift.Optional<(each $0_0).[M.Q]A>)", "packs", "<Pack{M.S, M.Box<M.S>}>", NULL,
                "(Swift.Optional<Swift.Int>, Swift.Optional<Swift.Int>)");
    check_subst("(Swift.Int, repeat each $0_0)", "packs", "<Pack{}>", NULL, "Swift.Int");
    check_subst("(repeat each $0_0) -> ()", "packs", "<Pack{M.S, M.F}>", NULL, "(M.S, M.F) -> ()");
    check_subst("M.Many<Pack{repeat (each $0_0).[M.Q]B}>", "packs", "<Pack{M.S, M.F}>", NULL,
                "M.Many<Pack{Swift.String, Swift.Array<Swift.Int>}>");
    check_subst("(repeat each $0_0)", "packs", "<Pack{M.S, repeat each $0_0}>", "packs", "(M.S, repeat each $0_0)");
    check_subst("$0_0.[M.Node]Next.[M.Node]Next", "nodes", "<$0_0>", "nodes", "$0_0");
    check_subst("$0_0.Type", "plain", "<any M.P>", NULL, "(any M.P).Type");
}

static void test_compose(void) {
    const GenSig *two = sig_of("two"), *plain = sig_of("plain");
    const Substs *inner = subs("<M.Box<$0_0>, $0_1>", two, two), *outer = subs("<M.S, Swift.Int>", two, NULL);
    const Substs *both = ty_substs_compose(cx, inner, outer, NULL);
    CHECK(both == subs("<M.Box<M.S>, Swift.Int>", two, NULL));
    CHECK_STR(subs_text(both), "<M.Box<M.S>, Swift.Int>");
    CHECK(ty_substs_compose(cx, ty_substs_identity(cx, two), outer, NULL) == outer);
    CHECK(ty_substs_compose(cx, outer, subs("<M.C>", plain, NULL), NULL) == outer);
    const Ty *bad[2] = {ty("Swift.Int"), ty("Swift.Int")};
    CHECK(!ty_substs(cx, two, bad, NULL));
}

static void test_opened(void) {
    const Ty *t = ty("(@opened(3, any M.Q), @opened(4, any M.Q).[M.Q]A)");
    CHECK_STR(ty_str(cx, ty_replace_opened(cx, t, 3, ty("M.S"))), "(M.S, @opened(4, any M.Q).[M.Q]A)");
    CHECK_STR(ty_str(cx, ty_replace_opened(cx, t, 4, ty("M.S"))), "(@opened(3, any M.Q), Swift.Int)");
    const Ty *fixed = ty_assoc(cx, ty("@opened(5, any M.Prim<Swift.Int, Swift.String>)"),
                               ty("@opened(3, any M.Q).[M.Q]A")->as.assoc.assoc, NULL);
    CHECK_STR(ty_str(cx, fixed), "Swift.Int");
}

/* ---- Conformances ---- */

static void test_conforms(void) {
    CHECK_STR(conf_text(conf("M.S", "P", NULL)), "M.S: M.P");
    CHECK_STR(conf_text(conf("M.D", "P", NULL)), "M.D: M.P");
    CHECK_STR(conf_text(conf("M.F", "Q", NULL)), "M.F: M.Q inherited (M.E<Swift.Int>: M.Q)");
    CHECK_STR(conf_text(conf("M.Box<M.S>", "P", NULL)), "M.Box<M.S>: M.P");
    CHECK_STR(conf_text(conf("Swift.Int", "Sendable", NULL)), "Swift.Int: Swift.Sendable marker");
    CHECK_STR(conf_text(conf("any Swift.Error", "Error", NULL)), "any Swift.Error: Swift.Error self");
    CHECK(conforms("M.C", "P", NULL) == TY_NO);
    CHECK(conforms("M.Box<Swift.Int>", "P", NULL) == TY_NO);
    CHECK(conforms("M.Box<M.Box<M.S>>", "P", NULL) == TY_YES);
    CHECK(conforms("any M.P", "P", NULL) == TY_NO);
    CHECK(conforms("(Swift.Int, Swift.Int)", "P", NULL) == TY_NO);
    CHECK(conforms("Swift.Optional<Swift.Int>", "Hashable", NULL) == TY_YES);
    CHECK(conforms("Swift.Optional<M.C>", "Hashable", NULL) == TY_NO);
    CHECK(conforms("M.Unique", "Copyable", NULL) == TY_NO);
    CHECK(conforms("M.C", "Copyable", NULL) == TY_YES);
    CHECK(conforms("M.Holder<Swift.Int>", "Copyable", NULL) == TY_YES);
    CHECK(conforms("M.Holder<M.Unique>", "Copyable", NULL) == TY_NO);
    CHECK(conforms("(Swift.Int, M.Unique)", "Copyable", NULL) == TY_NO);
    CHECK(conforms("M.Act", "Sendable", NULL) == TY_YES);
}

static void test_dependent(void) {
    const GenSig *seq = sig_of("seq"), *cls = sig_of("cls"), *nodes = sig_of("nodes");
    CHECK_STR(conf_text(conf("$0_0", "Sequence", seq)), "$0_0: Swift.Sequence abstract");
    CHECK_STR(conf_text(conf("$0_0.[Swift.Sequence]Element", "P", seq)), "$0_0.[Swift.Sequence]Element: M.P abstract");
    CHECK_STR(conf_text(conf("$0_0", "Q", cls)), "$0_0: M.Q inherited (M.E<Swift.Int>: M.Q)");
    CHECK(conforms("$0_0.[Swift.Sequence]Element", "P2", seq) == TY_NO);
    CHECK(conforms("$0_0.[Swift.Collection]SubSequence.[Swift.Collection]Index", "Comparable", seq) == TY_YES);
    CHECK(in("$0_0.[Swift.Collection]SubSequence.[Swift.Sequence]Element", seq) == in("$0_0.[Swift.Sequence]Element", seq));
    CHECK(in("$0_0.[M.Node]Next.[M.Node]Next.[M.Node]V", nodes) == in("$0_0.[M.Node]V", nodes));
    CHECK_STR(ty_str(cx, in("M.Box<$0_0>", seq)), "M.Box<$0_0>");
    CHECK(conforms("M.Box<$0_0.[Swift.Sequence]Element>", "P", seq) == TY_YES);
}

static void check_witness(const char *type, const char *proto, const char *assoc_in, const char *assoc, const char *want) {
    const Conf *c = conf(type, proto, NULL);
    const Dcl *a = NULL;
    DclList members;
    dcl_members(cx, decl(assoc_in), &members);
    for (uint32_t i = 0; i < members.count; i++)
        if (sv_eq_cstr(members.items[i]->name, assoc)) a = members.items[i];
    if (CHECK(c && a)) CHECK_STR(ty_str(cx, ty_witness_type(cx, c, a, NULL)), want);
}

static void test_witnesses(void) {
    check_witness("M.S", "Q", "Q", "A", "Swift.Int");
    check_witness("M.F", "Q", "Q", "B", "Swift.Array<Swift.Int>");
    check_witness("M.Box<M.Box<M.S>>", "Q", "Q", "B", "M.Box<M.Box<Swift.String>>");
    check_witness("Swift.Array<M.C>", "RandomAccessCollection", "Sequence", "Element", "M.C");
    check_witness("Swift.Dictionary<Swift.String, M.C>", "Collection", "Sequence", "Element",
                  "(key: Swift.String, value: M.C)");
    const Conf *array = conf("Swift.Array<M.C>", "RandomAccessCollection", NULL);
    CHECK_STR(conf_text(ty_base_conf(cx, array, decl("Sequence"))), "Swift.Array<M.C>: Swift.Sequence");
    const Ty *self = ty_param(cx, 0, 0, false);
    const Ty *index = in("$0_0.[Swift.Collection]Index", sig_of("seq"));
    CHECK_STR(conf_text(ty_witness_conf(cx, array, index, decl("Comparable"), NULL)), "Swift.Int: Swift.Comparable");
    CHECK_STR(conf_text(ty_witness_conf(cx, array, self, decl("BidirectionalCollection"), NULL)),
              "Swift.Array<M.C>: Swift.BidirectionalCollection");
}

/* ---- Looking at types ---- */

static void test_queries(void) {
    const GenSig *cls = sig_of("cls"), *bound = sig_of("bound"), *plain = sig_of("plain");
    CHECK(ty_is_void(ty("()")) && !ty_is_void(ty("Swift.Int")));
    CHECK(ty_is_never(cx, ty("Swift.Never")));
    CHECK(ty_wrapped(cx, ty("Swift.Optional<M.C>")) == ty("M.C") && !ty_wrapped(cx, ty("M.C")));
    CHECK(ty_optional(cx, ty("M.C")) == ty("Swift.Optional<M.C>"));
    CHECK(ty_is_class(cx, ty("M.C"), NULL) && ty_is_class(cx, ty("AnyObject"), NULL) && !ty_is_class(cx, ty("M.S"), NULL));
    CHECK(ty_is_class(cx, in("$0_0", cls), cls) && ty_is_class(cx, in("$0_0", bound), bound));
    CHECK(!ty_is_class(cx, in("$0_0", plain), plain));
    CHECK_STR(ty_str(cx, ty_superclass(cx, ty("M.F"), NULL)), "M.E<Swift.Int>");
    CHECK_STR(ty_str(cx, ty_superclass(cx, in("$0_0", cls), cls)), "M.E<Swift.Int>");
    CHECK(!ty_superclass(cx, ty("M.C"), NULL));
    CHECK_STR(subs_text(ty_nominal_substs(cx, ty("M.Pair<M.S, M.D>"), NULL)), "<M.S, M.D>");
    CHECK(!ty_nominal_substs(cx, ty("M.S"), NULL));
}

static void check_member(const char *type, const char *owner, const char *name, const char *around, const char *want) {
    const GenSig *sig = around ? sig_of(around) : NULL;
    DclList members;
    dcl_members(cx, decl(owner), &members);
    const Dcl *d = NULL;
    for (uint32_t i = 0; i < members.count; i++)
        if (sv_eq_cstr(members.items[i]->name, name)) d = members.items[i];
    if (CHECK(d != NULL)) CHECK_STR(ty_str(cx, ty_of_member(cx, in(type, sig), d, sig)), want);
}

static void test_members(void) {
    check_member("M.Choice<M.S>", "Choice", "none", NULL, "()");
    check_member("M.Choice<M.S>", "Choice", "one", NULL, "M.S");
    check_member("M.Choice<M.S>", "Choice", "two", NULL, "(M.S, x: Swift.Int)");
    check_member("M.Choice<M.S>", "Choice", "named", NULL, "Swift.Int");
    check_member("M.Choice<$0_0>", "Choice", "two", "two", "($0_0, x: $0_1)");
    check_member("Swift.Optional<M.C>", "Optional", "some", NULL, "M.C");
    check_member("M.Base<Swift.Int>", "Base", "value", NULL, "Swift.Int");
    check_member("M.Derived", "Base", "many", NULL, "Swift.Array<Swift.String>");
    check_member("M.Derived", "Derived", "own", NULL, "Swift.Int");
    check_member("M.Has", "HasV", "v", NULL, "Swift.Int");
    check_member("M.C", "Derived", "own", NULL, "_");
}

/* ---- What only damaged or unusual code has ---- */

static void test_loops(void) {
    static const char *const classes[] = {"M.LoopA", "M.LoopB", "M.LoopT<Swift.Int>", "M.UnderLoop"};
    for (size_t i = 0; i < sizeof classes / sizeof *classes; i++) {
        const Ty *t = ty(classes[i]);
        CHECK(!ty_superclass(cx, t, NULL) || !ty_known(ty_superclass(cx, t, NULL)));
        CHECK(conforms(classes[i], "P", NULL) != TY_YES);
        CHECK(ty_is_class(cx, t, NULL));
    }
    DclList top;
    const GenSig *sig = NULL;
    dcl_top_level(cx, 0, &top);
    for (uint32_t i = 0; i < top.count; i++)
        if (sv_eq_cstr(top.items[i]->name, "looped")) dcl_sig(cx, top.items[i], &sig);
    if (sig) CHECK(conforms("$0_0", "P", sig) != TY_YES);
    /* A type with itself in it twice: refused, and not after 2^200 steps. */
    for (uint32_t i = 0; i < top.count; i++)
        if (sv_eq_cstr(top.items[i]->name, "noEnd")) CHECK(!dcl_sig(cx, top.items[i], &sig));
}

/* What stands in a function with generics of its own is not that of the code around it. */
static void test_generic_lfuncs(void) {
    const GenSig *two = sig_of("two"), *plain = sig_of("plain");
    const char *text = "@convention(thin) <$0_0 where $0_0: M.Q, $0_0.[M.Q]A == Swift.Int> "
                       "(@in_guaranteed $0_0, @in_guaranteed $0_0.[M.Q]A) -> ()";
    const Ty *t = in(text, NULL), *around = in(text, two);
    CHECK(ty_known(t) && ty_is(t, TY_LFUNC) && around == t);
    CHECK(ty_reduce(cx, t, two) == t && ty_reduce(cx, t, plain) == t && ty_reduce(cx, t, NULL) == t);
    CHECK_STR(ty_str(cx, t), "@convention(thin) <$0_0 where $0_0: M.Q, $0_0.[M.Q]A == Swift.Int> "
                             "(@in_guaranteed $0_0, @in_guaranteed Swift.Int) -> ()");
    const Ty *args[2] = {t, ty("Swift.Int")};
    const Ty *both = ty_tuple(cx, (TyElem[]){{.type = ty_param(cx, 0, 0, false)}, {.type = t}}, 2);
    const Substs *s = ty_substs(cx, plain, args + 1, NULL);
    const Ty *r = s ? ty_subst(cx, both, s, NULL) : NULL;
    CHECK(r && r->as.tuple.elems[0].type == ty("Swift.Int") && r->as.tuple.elems[1].type == t);
}

/* What stands in a function stays as it is under its signature, also when the function calls itself. */
static void test_reduced(void) {
    static const char *const cases[][2] = {
        {"outer", "$0_0.[M.HasPart]Part.[M.Inner]Leaf"}, {"outer", "$0_0.[M.HasPart]Part"},
        {"codec", "$0_0.[M.Codec]Value"}, {"codec", "$0_0.[M.Codec]Packed"},
        {"gen", "$0_0.[M.Q]A"}, {"gen", "$0_0.[M.Q]B"}, {"gen", "($0_0, $0_0.[M.Q]A) -> $0_0.[M.Q]B"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const GenSig *sig = sig_of(cases[i][0]);
        const Ty *t = in(cases[i][1], sig);
        CHECK(ty_known(t) && ty_reduce(cx, t, sig) == t);
        const Substs *same = ty_substs_identity(cx, sig);
        CHECK(same && ty_subst(cx, t, same, sig) == t);
        CHECK(ty_reduce(cx, ty_subst(cx, t, same, NULL), sig) == t);
    }
}

static void test_opaque(void) {
    const Ty *plain = ty("@opaque(M.some(_:), 0)"), *wrapped = ty("@opaque(M.wrapped(_:), 0, <M.S>)");
    CHECK_STR(ty_str(cx, plain), "@opaque(M.some(_:), 0)");
    CHECK_STR(ty_str(cx, wrapped), "@opaque(M.wrapped(_:), 0, <M.S>)");
    CHECK_STR(conf_text(conf("@opaque(M.some(_:), 0)", "Q", NULL)), "@opaque(M.some(_:), 0): M.Q abstract");
    CHECK(conforms("@opaque(M.some(_:), 0)", "P", NULL) == TY_NO);
    CHECK_STR(ty_str(cx, ty("@opaque(M.some(_:), 0).[M.Q]A")), "@opaque(M.some(_:), 0).[M.Q]A");
    CHECK_STR(ty_str(cx, ty("@opaque(M.wrapped(_:), 0, <M.S>).[M.Q]A")), "Swift.Int");
    CHECK_STR(ty_str(cx, ty("@opaque(M.wrapped(_:), 0, <M.Box<M.S>>).[M.Q]B")), "Swift.Int");
    const GenSig *two = sig_of("two");
    CHECK_STR(ty_str(cx, in("@opaque(M.wrapped(_:), 0, <$0_0>).[M.Q]A", two)), "$0_1");
    check_subst("@opaque(M.wrapped(_:), 0, <$0_0>)", "two", "<M.S, Swift.Int>", NULL, "@opaque(M.wrapped(_:), 0, <M.S>)");
}

/* Refused with a reason: what the signature does not have, and conformances that are not there. */
static void test_refused_text(void) {
    const GenSig *two = sig_of("two");
    static const char *const types[] = {"$0_2", "$1_0", "each $0_0", "$0_1.[M.Q]A", "M.", "M..S", "M.S)"};
    static const char *const confs[] = {
        "M.C: M.Q", "M.S: M.P2", "$0_1: M.P abstract", "M.S: M.P abstract", "M.S: M.P marker", "M.S: M.P self",
        "M.F: M.Q inherited (M.S: M.Q)", "M.Box<M.C>: M.P",
    };
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        const char *at = types[i], *why = NULL;
        const Ty *t = ty_parse(cx, &at, two, &why);
        if (!CHECK((!t && why) || (t && *at))) fprintf(stderr, "    %s is %s\n", types[i], ty_str(cx, t));
    }
    for (size_t i = 0; i < sizeof confs / sizeof *confs; i++) {
        const char *at = confs[i], *why = NULL;
        const Conf *c = ty_parse_conf(cx, &at, two, &why);
        if (!CHECK(!c && why)) fprintf(stderr, "    %s is %s\n", confs[i], conf_text(c));
    }
}

/* Requirements that contradict each other. */
static void test_contradictions(void) {
    static const char *const texts[] = {
        "<$0_0 where $0_0 == Swift.Int, $0_0 == Swift.String>",
        "<$0_0 where $0_0: M.Q, $0_0.[M.Q]A == Swift.Int, $0_0.[M.Q]A: M.P>",
        "<$0_0, $0_1 where $0_0 == Swift.Array<$0_1>, $0_1 == Swift.Array<$0_0>>",
        "<$0_0 where $0_0.[M.Q]A: M.P>x", "<$0_0 where>", "<>", "<$0_1>",
    };
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) {
        const char *at = texts[i], *why = NULL;
        const GenSig *s = ty_parse_sig(cx, &at, &why);
        if (!CHECK(!s || *at)) fprintf(stderr, "    %s\n", texts[i]);
    }
}

/* What a protocol demands leads back to a type `any P` in it. */
static void test_ring(void) {
    const GenSig *ring = sig_of("ring");
    const Ty *item = in("$0_0.[M.Ring]Next.[M.Ring2]Part.[M.Ring3]Item", ring);
    CHECK_STR(ty_str(cx, ty_reduce(cx, item, ring)), "any M.Ring");
    const Ty *exist = ty("any M.Ring");
    CHECK(exist->kind == TY_EXIST && exist->as.exist.any_object);
}

int main(int argc, char **argv) {
    const char *folder = argc > 1 ? argv[1] : "tests/one/P02";
    char *library = read_file(folder, "library.swift"), *source = read_file(folder, "types.swift");
    cx = one_test_cx("M");
    if (CHECK(library && source) && CHECK(world_open(cx, library, source))) {
        test_text();
        test_bad_text();
        test_subst();
        test_compose();
        test_opened();
        test_conforms();
        test_dependent();
        test_witnesses();
        test_queries();
        test_members();
        test_contradictions();
        test_loops();
        test_generic_lfuncs();
        test_reduced();
        test_opaque();
        test_refused_text();
        test_ring();
    }
    one_test_cx_free(cx);
    free(library);
    free(source);
    return check_done("types");
}
