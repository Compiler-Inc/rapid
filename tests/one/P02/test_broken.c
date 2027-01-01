/*
 * test_broken.c: damaged, very long and very deep texts. Whatever stands there, reading ends with an answer or with a
 * reason, and what was read prints and reads again as the same thing.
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

static const GenSig *sig_of(const char *name) {
    DclList top;
    const GenSig *sig = NULL;
    dcl_top_level(cx, 0, &top);
    for (uint32_t i = 0; i < top.count; i++)
        if (sv_eq_cstr(top.items[i]->name, name)) dcl_sig(cx, top.items[i], &sig);
    CHECK(sig != NULL);
    return sig;
}

/* ---- Damage ---- */

typedef enum Form { TYPE, SIGNATURE, SUBSTS, CONFORMANCE } Form;

static const void *read_form(Form form, const char **at, const GenSig *sig, const char **why) {
    switch (form) {
    case TYPE: return ty_parse(cx, at, sig, why);
    case SIGNATURE: return ty_parse_sig(cx, at, why);
    case SUBSTS: return ty_parse_substs(cx, at, sig, sig, why);
    case CONFORMANCE: return ty_parse_conf(cx, at, sig, why);
    }
    return NULL;
}

static const char *print_form(Form form, const void *what) {
    OneText out = {.arena = cx->scratch};
    if (form == TYPE) ty_print(&out, what);
    if (form == SIGNATURE) ty_print_sig(&out, what);
    if (form == SUBSTS) ty_print_substs(&out, what);
    if (form == CONFORMANCE) ty_print_conf(&out, what);
    return out.items;
}

static unsigned read_well;

static void check_text_form(Form form, const char *text, const GenSig *sig) {
    const char *at = text, *why = NULL;
    const void *got = read_form(form, &at, sig, &why);
    if (!CHECK(at >= text && at <= text + strlen(text))) return;
    if (!got) {
        if (!CHECK(why || (form == SIGNATURE && !strncmp(text, "<>", 2)))) fprintf(stderr, "    no reason for %s\n", text);
        return;
    }
    read_well++;
    const char *again = print_form(form, got), *end = again;
    const void *twice = read_form(form, &end, sig, &why);
    if (!CHECK(twice == got && !*end))
        fprintf(stderr, "    %s\n    is written %s\n    and that is %s\n", text, again, twice ? print_form(form, twice) : why);
}

static void check_damaged(Form form, const char *text, const GenSig *sig) {
    static const char marks[] = "<>()[]{}.,:&~$_@`= -0179aM\x80";
    size_t n = strlen(text);
    char *copy = calloc(n + 2, 1);
    if (!copy) return;
    check_text_form(form, text, sig);
    for (size_t i = 0; i < n; i++) {
        memcpy(copy, text, i);
        copy[i] = 0;
        check_text_form(form, copy, sig);                   /* broken off */
        strcpy(copy + i, text + i + 1);
        check_text_form(form, copy, sig);                   /* one character less */
        strcpy(copy + i, text + i);
        for (size_t k = 0; k + 1 < sizeof marks; k++) {
            copy[i] = marks[k];
            check_text_form(form, copy, sig);               /* another one */
        }
        for (size_t k = 0; k + 1 < sizeof marks; k++) {
            copy[i] = marks[k];
            strcpy(copy + i + 1, text + i);
            check_text_form(form, copy, sig);               /* one more */
        }
    }
    free(copy);
}

static void test_damaged(void) {
    static const char *const types[] = {
        "M.Outer<Swift.Int>.Inner<Swift.String>", "(x: Swift.Int, any M.P & M.Q<.[M.Q]A == Swift.Int>)",
        "@M.Star @Sendable (inout Swift.Int, @noescape () -> (), isolated M.Act...) async throws(M.S) -> sending M.C",
        "any (M.P & M.Q).Type.Type", "(any M.P).Type", "@thick Swift.Int.Type", "any M.Prim<Swift.Int, Swift.String>",
        "@opened(3, any M.Q).[M.Q]A", "@element(1, each $0_0)", "Pack{repeat (Swift.Int, each $0_0)}",
        "@opaque(M.some(_:), 0)", "Swift.InlineArray<-4, Swift.Int>", "@dynamic_self M.C", "M.`odd name`",
        "@convention(thin) (@guaranteed M.C, @in_guaranteed $0_0) -> (@out Swift.Int, @error any Swift.Error)",
        "nonisolated(nonsending) @isolated(any) () -> ()", "(repeat (each $0_0).[M.Q]A)",
    };
    static const char *const sigs[] = {
        "<$0_0, each $0_1, $1_0: ~Swift.Copyable & ~Swift.Escapable where $0_0: M.Q, $0_0.[M.Q]A == Swift.Int>",
        "<$0_0, $0_1 where $0_0: M.E<Swift.Int>, $0_1: AnyObject>", "<each $0_0, each $0_1 where $0_0 ~ $0_1>",
        "<let $0_0, $0_1 where $0_1: M.Node, $0_1.[M.Node]V == Swift.Array<$0_1>>",
    };
    static const char *const confs[] = {
        "M.F: M.Q inherited (M.E<Swift.Int>: M.Q)", "M.Box<M.S>: M.P module M <M.S>",
        "Pack{M.S, M.D}: M.P pack (M.S: M.P, M.D: M.P)", "any Swift.Error: Swift.Error self",
        "(M.S, M.D): M.P builtin", "each $0_0: M.Q abstract",
    };
    const GenSig *packs = sig_of("packs"), *two = sig_of("two");
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        check_damaged(TYPE, types[i], NULL);
        check_damaged(TYPE, types[i], packs);
    }
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) check_damaged(SIGNATURE, sigs[i], NULL);
    for (size_t i = 0; i < sizeof confs / sizeof *confs; i++) {
        check_damaged(CONFORMANCE, confs[i], NULL);
        check_damaged(CONFORMANCE, confs[i], packs);
    }
    check_damaged(SUBSTS, "<M.Box<M.S>, Swift.Int | M.Box<M.S>: M.Q module M <M.S>>", two);
    check_damaged(SUBSTS, "<Pack{M.S, repeat each $0_0}>", packs);
}

/* ---- Deep and long ---- */

static char *repeated(const char *before, const char *middle, const char *after, uint32_t times) {
    size_t a = strlen(before), b = strlen(after), m = strlen(middle);
    char *text = malloc(times * (a + b) + m + 1), *to = text;
    if (!text) exit(1);
    for (uint32_t i = 0; i < times; i++, to += a) memcpy(to, before, a);
    memcpy(to, middle, m);
    to += m;
    for (uint32_t i = 0; i < times; i++, to += b) memcpy(to, after, b);
    *to = 0;
    return text;
}

/* Everything that walks a type gets to its end. */
static void check_deep_type(const Ty *t, const GenSig *sig) {
    const Conf *conf;
    const char *text = print_form(TYPE, t), *why = NULL;
    CHECK(ty_parse(cx, &text, sig, &why) == t && !*text);
    CHECK(ty_reduce(cx, t, sig) == t);
    if (sig) CHECK(ty_subst(cx, t, ty_substs_identity(cx, sig), sig) == t);
    const Ty *with = ty_replace_opened(cx, ty_opened(cx, 1, ty_exist(cx, NULL, 0, NULL, false, NULL, 0)), 1, t);
    CHECK(with == t);
    ty_conforms(cx, t, dcl_find_type(cx, "Swift", "Hashable"), sig, &conf);
    ty_conforms(cx, t, dcl_find_type(cx, "Swift", "Copyable"), sig, &conf);
}

static void check_deep(Form form, const char *before, const char *middle, const char *after, const GenSig *sig) {
    static const uint32_t depths[] = {50, 4000, 200000};
    for (size_t i = 0; i < sizeof depths / sizeof *depths; i++) {
        char *text = repeated(before, middle, after, depths[i]);
        const char *at = text, *why = NULL;
        const void *got = read_form(form, &at, sig, &why);
        if (!CHECK(got || why)) fprintf(stderr, "    %u times %s\n", depths[i], before);
        if (i == 0 && !CHECK(got && !*at)) fprintf(stderr, "    %s: %s\n", text, why);
        if (got && form == TYPE) check_deep_type(got, sig);
        free(text);
    }
}

static void test_deep(void) {
    const GenSig *nodes = sig_of("nodes"), *two = sig_of("two");
    check_deep(TYPE, "(", "Swift.Int", ")", NULL);
    check_deep(TYPE, "(x: ", "Swift.Int", ")", NULL);
    check_deep(TYPE, "Swift.Optional<", "$0_0.[M.Q]A", ">", two);
    check_deep(TYPE, "() -> ", "()", "", NULL);
    check_deep(TYPE, "@Sendable (@noescape () -> ()) -> ", "()", "", NULL);
    check_deep(TYPE, "repeat ", "Swift.Int", "", NULL);
    check_deep(TYPE, "", "Swift.Int", ".Type", NULL);
    check_deep(TYPE, "", "$0_0", ".[M.Node]Next", nodes);
    check_deep(TYPE, "Pack{", "M.S", "}", NULL);
    check_deep(TYPE, "@dynamic_self ", "M.C", "", NULL);
    check_deep(TYPE, "any M.Prim<Swift.Int, ", "M.C", ">", NULL);
    char *text = repeated("M.F: M.Q inherited (", "M.E<Swift.Int>: M.Q", ")", 200000);
    const char *at = text, *why = NULL;
    CHECK(!ty_parse_conf(cx, &at, NULL, &why) && why);
    free(text);
}

int main(int argc, char **argv) {
    const char *folder = argc > 1 ? argv[1] : "tests/one/P02";
    char *library = read_file(folder, "library.swift"), *source = read_file(folder, "types.swift");
    cx = one_test_cx("M");
    if (CHECK(library && source) && CHECK(world_open(cx, library, source))) {
        test_damaged();
        test_deep();
        CHECK(read_well > 1000);
        printf("%u damaged texts still say something\n", read_well);
    }
    one_test_cx_free(cx);
    free(library);
    free(source);
    return check_done("broken");
}
