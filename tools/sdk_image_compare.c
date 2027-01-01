/* sdk_image_compare: what an SDK image knew and a newer one does not.
 * usage: sdk_image_compare <old image> <new image> <accepted losses>
 * Status 1 when a declaration, set of generic requirements, signature, symbol, mangled name or
 * conformance is gone and the list of accepted losses does not have it. A line of the list is
 *   <what><TAB><name, with * for any text><TAB><reason>
 * where <what> is as this program prints it. Values are compared for names and symbols only. */
#include "../sdk/sdk_build.h"

#include <stdarg.h>
#include <stdlib.h>

enum { MAX_NESTING = 64 };

typedef enum What { DECLARATION, GENERICS, SIGNATURE, SYMBOL, MANGLED, CONFORMANCE, WHAT_COUNT } What;
static const char *const what_names[] = { "declaration", "generics", "signature", "symbol", "mangled", "conformance" };

typedef struct Side {
    SdkImage *img;
    const char **paths;              /* by id, made when first asked for */
} Side;

typedef struct Accepted {
    What what;
    const char *pattern;
    uint32_t used;
    struct Accepted *next;
} Accepted;

typedef struct Compare {
    Arena arena;
    Side old, new;
    SdkMap known;                    /* everything the new image has, with how often */
    Accepted *accepted;
    uint32_t before[WHAT_COUNT], now[WHAT_COUNT], fine[WHAT_COUNT], lost[WHAT_COUNT];
} Compare;

static const char *text(Compare *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static const char *text(Compare *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = arena_alloc(&c->arena, (size_t)n + 1, 1);
    va_start(ap, fmt);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return s;
}

/* ---- Names ---- */

static const char *module_name(const SdkImage *img, SdkModuleId id) {
    SdkModule m;
    return sdk_module(img, id, &m) ? m.name : "?";
}

/* The full name of a declaration, for an operator or a subscript of the old image with the labels that
 * are written: `subscript(index: Int)` has none, and an older image may call it subscript(index:). */
static const char *name_of(Compare *c, const Side *s, SdkDeclId id, const SdkDecl *d) {
    bool is_operator = d->kind == DECL_FUNC && d->name[0] && strchr("/=-+!*%<>&|^~?.", d->name[0]);
    SdkSignature signature;
    if (s != &c->old || (d->kind != DECL_SUBSCRIPT && !is_operator) || !sdk_signature(s->img, id, &signature))
        return d->full_name;
    const char *name = text(c, "%s(", d->name);
    for (uint32_t i = 0; i < signature.param_count; i++) {
        const char *label = signature.params[i].label;
        name = text(c, "%s%s:", name, label && label[0] ? label : "_");
    }
    return text(c, "%s)", name);
}

/* "Module.Type.member(_:)", "extension Module.Type"; "?" stands for a type that is not known. */
static const char *path_of(Compare *c, Side *s, SdkDeclId id, int nesting) {
    SdkDecl d;
    if (nesting > MAX_NESTING || !sdk_decl(s->img, id, &d)) return "?";
    if (s->paths[id]) return s->paths[id];
    const char *type = d.nominal ? path_of(c, s, d.nominal, nesting + 1) : d.parent ? "?" : module_name(s->img, d.module);
    return s->paths[id] = d.kind == DECL_EXTENSION ? text(c, "extension %s", type)
                                                   : text(c, "%s.%s", type, name_of(c, s, id, &d));
}

/* ---- Counting ---- */

static uint32_t count_of(const SdkMap *m, const char *key) {
    uint32_t n = 0;
    sdk_map_get(m, sv_from_cstr(key), &n);
    return n;
}

static void add(SdkMap *m, const char *key) { sdk_map_put(m, sv_from_cstr(key), count_of(m, key) + 1); }

static bool take(SdkMap *m, const char *key) {
    uint32_t n = count_of(m, key);
    if (n) sdk_map_put(m, sv_from_cstr(key), n - 1);
    return n > 0;
}

/* Two keys for what belongs to a declaration: the second does not say of which type it is a member,
 * so that a type that was not known before and is known now is no loss. */
typedef struct Keys { const char *exact, *loose; } Keys;

static Keys keys_of(Compare *c, Side *s, What what, SdkDeclId id, const SdkDecl *d) {
    const char *module = module_name(s->img, d->module), *kind = ast_decl_kind_name(d->kind);
    return (Keys){ text(c, "%d\t%s\t%s\t%s", what, module, kind, path_of(c, s, id, 0)),
                   text(c, "%d\t%s\t%s\t\t%s", what, module, kind, name_of(c, s, id, d)) };
}

/* The same for a name or symbol of a declaration. It may stand at several declarations. */
static Keys name_keys(Compare *c, Side *s, What what, SdkDeclId id, const char *name) {
    return (Keys){ text(c, "%d\t%s\t%s", what, path_of(c, s, id, 0), name), text(c, "%d\t\t%s", what, name) };
}

static bool has(Side *s, What what, SdkDeclId id, const SdkDecl *d) {
    SdkSignature signature;
    if (what == GENERICS) return !(d->flags & SDK_DECL_GENERICS_UNKNOWN);
    return what == DECLARATION || sdk_signature(s->img, id, &signature);
}

static const char *conformance_key(Compare *c, Side *s, const SdkConformance *k) {
    return text(c, "%d\t%s: %s", CONFORMANCE, path_of(c, s, k->nominal, 0), path_of(c, s, k->protocol, 0));
}

/* ---- The accepted losses ---- */

static bool matches(const char *pattern, const char *s) {
    const char *star = NULL, *from = NULL;
    while (*s) {
        if (*pattern == '*') { star = ++pattern; from = s; }
        else if (*pattern == *s) { pattern++; s++; }
        else if (star) { pattern = star; s = ++from; }
        else return false;
    }
    while (*pattern == '*') pattern++;
    return *pattern == 0;
}

static bool read_accepted(Compare *c, SdkTsv *t, const char *path) {
    StrView f[3];
    Accepted **end = &c->accepted;
    if (!sdk_tsv_open(t, path)) { fprintf(stderr, "sdk_image_compare: %s: cannot be read\n", path); return false; }
    for (int n; (n = sdk_tsv_row(t, &c->arena, f, 3)) != 0;) {
        if (n > 0 && f[0].len && f[0].ptr[0] == '#') continue;
        int what = 0;
        while (n == 3 && what < WHAT_COUNT && !sv_eq_cstr(f[0], what_names[what])) what++;
        if (n != 3 || what == WHAT_COUNT || !f[1].len || !f[2].len) {
            fprintf(stderr, "sdk_image_compare: %s:%u: expected a kind of loss, a name and a reason\n", path, t->line);
            return false;
        }
        Accepted *a = arena_alloc_zero(&c->arena, sizeof(*a), 8);
        *a = (Accepted){ (What)what, arena_copy_bytes(&c->arena, f[1].ptr, f[1].len), 0, NULL };
        *end = a;
        end = &a->next;
    }
    return true;
}

static void lose(Compare *c, What what, SdkDeclId id, const SdkDecl *d, const char *detail) {
    const char *name = text(c, "%s %s%s%s", ast_decl_kind_name(d->kind), path_of(c, &c->old, id, 0), detail ? " " : "",
                            detail ? detail : "");
    for (Accepted *a = c->accepted; a; a = a->next)
        if (a->what == what && matches(a->pattern, name)) { a->used++; c->fine[what]++; return; }
    c->lost[what]++;
    printf("lost\t%s\t%s\n", what_names[what], name);
}

/* ---- Comparing ---- */

static void add_name(Compare *c, What what, SdkDeclId id, const char *name) {
    if (!name) return;
    Keys keys = name_keys(c, &c->new, what, id, name);
    add(&c->known, keys.exact);
    add(&c->known, keys.loose);
    c->now[what]++;
}

static void add_decl(Compare *c, SdkDeclId id) {
    SdkDecl d;
    SdkConformance k;
    if (!sdk_decl(c->new.img, id, &d)) return;
    for (What w = DECLARATION; w <= SIGNATURE; w++) {
        if (!has(&c->new, w, id, &d)) continue;
        Keys keys = keys_of(c, &c->new, w, id, &d);
        add(&c->known, keys.exact);
        add(&c->known, keys.loose);
        c->now[w]++;
    }
    for (int s = 0; s < SDK_SYM_KIND_COUNT; s++) add_name(c, SYMBOL, id, sdk_symbol(c->new.img, id, (SdkSymbolKind)s));
    add_name(c, MANGLED, id, sdk_mangled(c->new.img, id));
    for (uint32_t i = 0, n = sdk_conformance_count(c->new.img, id); i < n; i++) {
        if (!sdk_conformance_at(c->new.img, id, i, &k)) continue;
        add(&c->known, conformance_key(c, &c->new, &k));
        c->now[CONFORMANCE]++;
    }
}

static bool type_known(const SdkDecl *d) { return d->nominal || !d->parent; }

static void check_name(Compare *c, What what, SdkDeclId id, const SdkDecl *d, const char *name) {
    if (!name) return;
    Keys keys = name_keys(c, &c->old, what, id, name);
    c->before[what]++;
    if (!count_of(&c->known, type_known(d) ? keys.exact : keys.loose)) lose(c, what, id, d, name);
}

/* What belongs to a declaration that is gone is not listed again. */
static void check_decl(Compare *c, SdkDeclId id) {
    SdkDecl d;
    SdkConformance k;
    if (!sdk_decl(c->old.img, id, &d)) return;
    for (What w = DECLARATION; w <= SIGNATURE; w++) {
        if (!has(&c->old, w, id, &d)) continue;
        Keys keys = keys_of(c, &c->old, w, id, &d);
        c->before[w]++;
        bool exact = take(&c->known, keys.exact), loose = take(&c->known, keys.loose);
        if (type_known(&d) ? exact : loose) continue;
        lose(c, w, id, &d, NULL);
        if (w == DECLARATION) return;
    }
    for (int s = 0; s < SDK_SYM_KIND_COUNT; s++) check_name(c, SYMBOL, id, &d, sdk_symbol(c->old.img, id, (SdkSymbolKind)s));
    check_name(c, MANGLED, id, &d, sdk_mangled(c->old.img, id));
    for (uint32_t i = 0, n = sdk_conformance_count(c->old.img, id); i < n; i++) {
        if (!sdk_conformance_at(c->old.img, id, i, &k)) continue;
        c->before[CONFORMANCE]++;
        if (!take(&c->known, conformance_key(c, &c->old, &k)))
            lose(c, CONFORMANCE, id, &d, path_of(c, &c->old, k.protocol, 0));
    }
}

static bool compare(Compare *c) {
    for (uint32_t i = 1, n = sdk_decl_count(c->new.img); i <= n; i++) add_decl(c, i);
    for (uint32_t i = 1, n = sdk_decl_count(c->old.img); i <= n; i++) check_decl(c, i);
    bool same = true;
    for (Accepted *a = c->accepted; a; a = a->next)
        if (!a->used) printf("not needed any more\t%s\t%s\n", what_names[a->what], a->pattern);
    for (int w = 0; w < WHAT_COUNT; w++) {
        printf("%-12s %7u before, %7u now, %u lost, %u lost with a reason\n", what_names[w], c->before[w], c->now[w],
               c->lost[w], c->fine[w]);
        same = same && c->lost[w] == 0;
    }
    return same;
}

/* ---- */

static bool open_side(Side *s, const char *path) {
    char err[256] = "";
    s->img = sdk_image_open(path, err, sizeof(err));
    if (!s->img) { fprintf(stderr, "sdk_image_compare: %s\n", err); return false; }
    s->paths = calloc((size_t)sdk_decl_count(s->img) + 1, sizeof(*s->paths));
    if (!s->paths) fprintf(stderr, "sdk_image_compare: out of memory\n");
    return s->paths != NULL;
}

static void close_side(Side *s) {
    sdk_image_close(s->img);
    free(s->paths);
}

int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: %s <old image> <new image> <accepted losses>\n", argv[0]); return 2; }
    Compare c = {0};
    SdkTsv list = {0};
    arena_init(&c.arena, 1u << 20);
    int status = 2;
    if (open_side(&c.old, argv[1]) && open_side(&c.new, argv[2]) && read_accepted(&c, &list, argv[3]))
        status = compare(&c) ? 0 : 1;
    if (list.text) sdk_tsv_close(&list);
    sdk_map_free(&c.known);
    close_side(&c.old);
    close_side(&c.new);
    arena_free(&c.arena);
    if (fflush(stdout) != 0) { perror("output"); status = 2; }
    return status;
}
