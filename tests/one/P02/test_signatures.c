/*
 * test_signatures.c: minimal signatures against those of the stock compiler. probes/<name>.sig holds what
 * `swift-frontend -typecheck -debug-generic-signatures` (6.4.4) says about probes/<name>.swift: line:column of a
 * declaration, `R` for what a protocol demands, and the signature.
 */
#include "check.h"
#include "world.h"
#include <time.h>

static char *read_file(const char *folder, const char *name, const char *end) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s%s", folder, name, end);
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

/* ---- As the stock compiler writes it ---- */

/* Module names left out, `$` as tau, the Self of a protocol by name. */
static void stock_words(OneText *out, const char *s, bool self) {
    while (*s) {
        if (!strncmp(s, "M.", 2)) s += 2;
        else if (!strncmp(s, "Swift.", 6)) s += 6;
        else if (self && !strncmp(s, "$0_0", 4)) one_text(out, "Self"), s += 4;
        else if (*s == '$') one_text(out, "\xcf\x84_"), s++;
        else {
            const char *start = s;
            while ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_') s++;
            s += s == start;
            one_text_sv(out, sv_make(start, (uint32_t)(s - start)));
        }
    }
}

static const char *stock_type(OneCx *cx, const Ty *t, bool self) {
    OneText out = {.arena = cx->arena};
    stock_words(&out, ty_str(cx, t), self);
    return out.items;
}

static const char *stock_proto(OneCx *cx, const Dcl *d) {
    return stock_type(cx, ty_exist(cx, &d, 1, NULL, false, NULL, 0), false) + strlen("any ");
}

static bool about_packs(const GenReq *r) {
    return (r->subject->flags & TY_HAS_PACK) || (r->type && (r->type->flags & TY_HAS_PACK));
}

static void stock_req(OneCx *cx, OneText *out, const GenReq *r, bool self) {
    const char *s = stock_type(cx, r->subject, self), *t = r->type ? stock_type(cx, r->type, self) : NULL;
    if (r->kind == GEN_SAME_SHAPE) {
        one_text(out, "(repeat (%s, %s)) : Any", s, t);
        return;
    }
    if (about_packs(r)) one_text(out, "repeat ");
    one_text(out, "%s", s);
    switch (r->kind) {
    case GEN_CONFORMS: one_text(out, " : %s", stock_proto(cx, r->proto)); break;
    case GEN_INVERSE: one_text(out, " : ~%s", stock_proto(cx, r->proto)); break;
    case GEN_SUPERCLASS: one_text(out, " : %s", t); break;
    case GEN_ANY_OBJECT: one_text(out, " : AnyObject"); break;
    default: one_text(out, " == %s", t); break;
    }
}

static void stock_flags(OneCx *cx, OneText *out, const GenSig *s, bool self, uint32_t *n) {
    for (uint32_t d = 0, p = 0; d < s->depth_count; d++)
        for (uint32_t i = 0; i < s->depth_counts[d]; i++, p++) {
            const char *name = stock_type(cx, ty_param(cx, d, i, false), self);
            if (s->params[p].not_copyable) one_text(out, "%s%s : ~Copyable", (*n)++ ? ", " : " where ", name);
            if (s->params[p].not_escapable) one_text(out, "%s%s : ~Escapable", (*n)++ ? ", " : " where ", name);
        }
}

static const char *stock_sig(OneCx *cx, const GenSig *s, bool self) {
    OneText out = {.arena = cx->arena};
    uint32_t n = 0;
    one_text(&out, "<");
    for (uint32_t d = 0; d < s->depth_count; d++)
        for (uint32_t i = 0; i < s->depth_counts[d]; i++, n++) {
            const GenParam *p = &s->params[n];
            const char *name = stock_type(cx, ty_param(cx, d, i, false), self);
            one_text(&out, "%s%s%s%s", n ? ", " : "", p->is_pack ? "each " : p->is_value ? "let " : "", name,
                     p->is_value ? " : Int" : "");
        }
    n = 0;
    for (int inverse = 0; inverse < 2; inverse++) {     /* they come last in that text */
        for (uint32_t i = 0; i < s->req_count; i++) {
            if ((s->reqs[i].kind == GEN_INVERSE) != inverse) continue;
            one_text(&out, n++ ? ", " : " where ");
            stock_req(cx, &out, &s->reqs[i], self);
        }
        if (inverse) continue;
        stock_flags(cx, &out, s, self, &n);
    }
    one_text(&out, ">");
    return out.items;
}

/* ---- Comparing ---- */

static unsigned compared, wrong, absent, listed;
static double solving;

/* What stands behind "line:column " in the list, or NULL. */
static const char *expected(OneCx *cx, const char *list, SrcLoc loc, bool demands) {
    char key[64];
    int n = snprintf(key, sizeof key, "%u:%u %s<", loc.line, loc.col, demands ? "R " : "");
    for (const char *s = list; s && *s; s = strchr(s, '\n') ? strchr(s, '\n') + 1 : NULL)
        if (!strncmp(s, key, (size_t)n))
            return one_printf(cx->arena, "%.*s", (int)strcspn(s + n - 1, "\n"), s + n - 1);
    return NULL;
}

/* Reading the text gives the same signature, and making it again out of its own requirements as well. */
static void check_again(OneCx *cx, const GenSig *sig) {
    OneText out = {.arena = cx->arena};
    const char *why = NULL;
    ty_print_sig(&out, sig);
    const char *text = out.items;
    const GenSig *read = ty_parse_sig(cx, &text, &why);
    if (!CHECK(read == sig && !*text)) fprintf(stderr, "    %s\n    %s\n", out.items, why ? why : "another one");
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const Ty *t = sig->reqs[i].type;
        if (!t || sig->reqs[i].kind == GEN_SAME_SHAPE) continue;
        const Ty *once = ty_reduce(cx, t, sig);
        if (!CHECK(ty_known(once) && ty_reduce(cx, once, sig) == once)) fprintf(stderr, "    in %s\n", out.items);
        if (sig->reqs[i].kind == GEN_SAME_TYPE) CHECK(ty_reduce(cx, sig->reqs[i].subject, sig) == once);
    }
}

/* Packs are only used in expansions. */
static const Ty *usable(OneCx *cx, const Ty *t) {
    if (!(t->flags & TY_HAS_PACK)) return t;
    TyElem e = {.type = ty_pack_expansion(cx, t)};
    return ty_tuple(cx, &e, 1);
}

/* Every type that can be named in the signature, some steps deep, is its own reduced form, and stays what it is when the
 * parameters are replaced by themselves. */
static void check_reduced(OneCx *cx, const GenSig *sig) {
    enum { MOST = 60 };
    const Ty *types[MOST];
    uint32_t count = 0;
    for (uint32_t d = 0, p = 0; d < sig->depth_count; d++)
        for (uint32_t i = 0; i < sig->depth_counts[d]; i++, p++)
            if (count < MOST) types[count++] = ty_reduce(cx, ty_param(cx, d, i, sig->params[p].is_pack), sig);
    const Substs *same = ty_substs_identity(cx, sig);
    CHECK(same != NULL);
    for (uint32_t i = 0; i < count; i++) {
        const Ty *again = ty_reduce(cx, types[i], sig), *use = usable(cx, types[i]);
        const Ty *put = same ? ty_subst(cx, use, same, sig) : use;
        if (!CHECK(ty_known(types[i]) && again == types[i] && put == use))
            fprintf(stderr, "    %s: again %s, itself put in %s, in %s\n", ty_str(cx, types[i]), ty_str(cx, again),
                    ty_str(cx, put), stock_sig(cx, sig, false));
        for (uint32_t k = 0; ty_is_param_like(types[i]) && k < world.all.count && count < MOST; k++) {
            const Dcl *a = world.all.items[k];
            const Conf *conf;
            if (a->kind != DCL_ASSOC || w_assoc_root(a->parent, a->name) != a) continue;
            if (ty_conforms(cx, types[i], a->parent, sig, &conf) != TY_YES) continue;
            const Ty *t = ty_assoc(cx, types[i], a, sig);
            uint32_t at = 0;
            while (at < count && types[at] != t) at++;
            if (at == count) types[count++] = t;
        }
    }
}

static void compare(OneCx *cx, const char *probe, const char *list, const Dcl *d, bool demands) {
    const char *want = expected(cx, list, d->loc, demands);
    if (!want) {
        absent++;
        return;
    }
    const GenSig *sig = NULL;
    struct timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    if (demands) sig = dcl_req_sig(cx, d);
    else dcl_sig(cx, d, &sig);
    clock_gettime(CLOCK_MONOTONIC, &to);
    solving += (double)(to.tv_sec - from.tv_sec) * 1e6 + (double)(to.tv_nsec - from.tv_nsec) / 1e3;
    const char *got = sig ? stock_sig(cx, sig, demands) : w_of(d)->reqs_state == 3 ? "not read by world.h" : "not known";
    compared++;
    bool same = !strcmp(got, want);
    checks_run++;
    checks_failed += !same;
    wrong += !same;
    if (!same) fprintf(stderr, "%s:%u:%u\n    got  %s\n    want %s\n", probe, d->loc.line, d->loc.col, got, want);
    if (sig) check_again(cx, sig);
    if (sig && !demands) check_reduced(cx, sig);
}

static void compare_all(OneCx *cx, const char *probe, const char *list, const DclList *decls) {
    for (uint32_t i = 0; i < decls->count; i++) {
        const Dcl *d = decls->items[i];
        DclList members;
        if (d->kind == DCL_PROTOCOL) compare(cx, probe, list, d, true);
        else if (dcl_is_type(d) || d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT)
            compare(cx, probe, list, d, false);
        if ((dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_EXTENSION) && dcl_members(cx, d, &members))
            compare_all(cx, probe, list, &members);
    }
}

static void run_probe(const char *folder, const char *library, const char *name) {
    char probe_folder[1024];
    snprintf(probe_folder, sizeof probe_folder, "%s/probes", folder);
    char *source = read_file(probe_folder, name, ".swift"), *list = read_file(probe_folder, name, ".sig");
    OneCx *cx = one_test_cx("M");
    DclList top;
    for (const char *s = list; s && *s; s++) listed += *s == '\n';
    unsigned before = compared, wrong_before = wrong;
    double time_before = solving;
    if (CHECK(source && list && world_open(cx, library, source)) && CHECK(dcl_top_level(cx, 0, &top)))
        compare_all(cx, name, list, &top);
    printf("%-12s %3u signatures, %u wrong, %.0f us\n", name, compared - before, wrong - wrong_before,
           solving - time_before);
    one_test_cx_free(cx);
    free(source);
    free(list);
}

/* test_signatures [folder [probe]]: another folder with a library.swift, one probe in its probes/ */
int main(int argc, char **argv) {
    static const char *const probes[] = {
        "p01_single", "p02_assoc", "p03_packs", "p04_context", "p05_ext", "p06_conf", "p07_order", "p08_inverse",
        "p09_value", "p10_local", "p12_conf2", "p14_std", "p20_more", "p21_packs", "p22_hard", "p23_mutual", "p24_review",
    };
    const char *folder = argc > 1 ? argv[1] : "tests/one/P02";
    char *library = read_file(folder, "library", ".swift");
    if (!CHECK(library != NULL)) return check_done("signatures");
    if (argc > 2) run_probe(folder, library, argv[2]);
    for (size_t i = 0; argc <= 2 && i < sizeof probes / sizeof *probes; i++) run_probe(folder, library, probes[i]);
    free(library);
    printf("%u of %u entries compared; %u declarations without an entry\n", compared, listed, absent);
    return check_done("signatures");
}
