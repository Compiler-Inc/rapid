/* extract_clang.c: how the headers of one module look in Swift. Writes <M>.clang.swift, the
 * synthesized interface, and <M>.clang.tsv, the identity of each declaration in it.
 *
 * Rows of <M>.clang.tsv are sorted by all columns, so that two readers can be compared:
 *   path         `UIView.animate(withDuration:animations:)`, without the module
 *   kind         as ast_decl_kind would name it: class, func, var, case, ...
 *   static       1 for a member of the type itself
 *   usr          c:... of a header declaration, s:... of one that importing adds
 *   declaration  without attributes of the platform, to tell overloads apart
 *   mangled      "$sSo6UIViewC", types only, as the stock compiler gave it
 *   origin       clang, import (added by importing), swift (belongs to the overlay)
 *   conformances usrs of protocols and of the superclass that the declaration states
 *   generics     `param Name depth index` and `kind subject other`, separated by semicolons, with
 *                those of the containing types
 *   module       the module of the first component of the path
 *   available    arguments of an @available for the target's platform, "" when there is none
 *   inherits     of a type: names of its superclass and protocols, with their modules
 *   mode6        its own name in Swift 6 mode when that is another one, `?` when it is not known */
#include "sdk_build.h"
#include "sdk_demangle.h"
#include "target.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef enum { FROM_CLANG, FROM_IMPORT, FROM_SWIFT } Origin;

typedef struct Row {
    const char *path, *usr, *decl, *mangled, *conformances, *generics, *available, *inherits, *superclass;
    const char *kind;
    uint32_t root;               /* module of the first component, index in Graph.roots */
    bool is_static, in_extension;
    bool found;                  /* the last client has a type for the name, and it is this one */
    const char *mode6;           /* NULL: the same name in Swift 6 mode */
    const char *other;           /* the mangled name of another type that a client found for the name */
    Origin origin;
} Row;

typedef struct Text { char *data; size_t len, cap; } Text;

typedef struct Names { char **items; uint32_t count, cap; } Names;

typedef struct Graph {
    Arena arena;
    Row *rows;
    uint32_t count, cap;
    const char **roots;
    uint32_t root_count, root_cap;
    SdkMap by_usr;               /* index of the first row, types before others */
    Text text;
    Names explicit;              /* submodules that importing the module leaves out */
    bool in_submodule;
    SdkMap hidden_names;         /* aliases that no program can name: index in hidden */
    const char **hidden;         /* the types they stand for */
    uint32_t hidden_count, hidden_cap;
} Graph;

typedef struct Job {
    const SdkExtract *x;
    const char *module;
    char *err;
    size_t err_cap;
    char *work;                  /* directory for temporary files */
    char *preinclude;            /* definitions of enums declared by this module */
    const char *mode;            /* language mode of the symbol graphs */
} Job;

static bool fail(Job *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool fail(Job *j, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(j->err, j->err_cap, fmt, ap);
    va_end(ap);
    return false;
}

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t size) {
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap : 64;
    while (n < need) {
        if (n > UINT32_MAX / 2) { fprintf(stderr, "sdk extract: table too large\n"); exit(2); }
        n *= 2;
    }
    void *q = realloc(p, (size_t)n * size);
    if (!q) { fprintf(stderr, "sdk extract: out of memory\n"); exit(2); }
    *cap = n;
    return q;
}

static void text_add(Text *t, const char *s, size_t n) {
    if (t->len + n + 1 > t->cap) {
        size_t cap = t->cap ? t->cap : 256;
        while (cap < t->len + n + 1) cap *= 2;
        char *d = realloc(t->data, cap);
        if (!d) { fprintf(stderr, "sdk extract: out of memory\n"); exit(2); }
        t->data = d;
        t->cap = cap;
    }
    memcpy(t->data + t->len, s, n);
    t->len += n;
    t->data[t->len] = 0;
}

static char *join(const char *a, const char *b, const char *c, const char *d) {
    size_t n = strlen(a) + strlen(b) + strlen(c) + strlen(d) + 1;
    char *s = malloc(n);
    if (!s) { fprintf(stderr, "sdk extract: out of memory\n"); exit(2); }
    snprintf(s, n, "%s%s%s%s", a, b, c, d);
    return s;
}

static const char *keep(Graph *g, StrView s) {
    return arena_copy_bytes(&g->arena, s.ptr, s.len);
}

/* ---- Symbol graph ---- */

typedef struct KindName { const char *graph, *name; bool is_static; } KindName;

static const KindName kind_names[] = {
    { "swift.class", "class", false }, { "swift.struct", "struct", false },
    { "swift.enum", "enum", false }, { "swift.protocol", "protocol", false },
    { "swift.enum.case", "case", false }, { "swift.init", "init", false },
    { "swift.deinit", "deinit", false }, { "swift.typealias", "typealias", false },
    { "swift.associatedtype", "associatedtype", false }, { "swift.macro", "macro", false },
    { "swift.func", "func", false }, { "swift.func.op", "func", false },
    { "swift.method", "func", false }, { "swift.type.method", "func", true },
    { "swift.var", "var", false }, { "swift.property", "var", false },
    { "swift.type.property", "var", true }, { "swift.subscript", "subscript", false },
    { "swift.type.subscript", "subscript", true }, { "swift.extension", "extension", false },
};

static const KindName *find_kind(StrView s) {
    for (size_t i = 0; i < sizeof(kind_names) / sizeof(kind_names[0]); i++)
        if (sv_eq_cstr(s, kind_names[i].graph)) return &kind_names[i];
    return NULL;
}

static bool is_type_kind(const char *kind) {
    return !strcmp(kind, "class") || !strcmp(kind, "struct") || !strcmp(kind, "enum") ||
           !strcmp(kind, "protocol");
}

/* Reads one object and keeps the string value of `key`. */
static bool string_member(SdkJson *j, Graph *g, const char *key, const char **out) {
    if (sdk_json_next(j) != SDK_JSON_OBJ) return false;
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) return true;
        if (t != SDK_JSON_KEY) return false;
        if (!sv_eq_cstr(sdk_json_text(j), key)) {
            if (!sdk_json_skip(j)) return false;
            continue;
        }
        if (sdk_json_next(j) != SDK_JSON_STR) return false;
        *out = keep(g, sdk_json_text(j));
    }
}

static bool read_path(SdkJson *j, Graph *g, const char **out) {
    g->text.len = 0;
    if (sdk_json_next(j) != SDK_JSON_ARR) return false;
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_ARR_END) break;
        if (t != SDK_JSON_STR) return false;
        if (g->text.len) text_add(&g->text, ".", 1);
        StrView s = sdk_json_text(j);
        text_add(&g->text, s.ptr, s.len);
    }
    *out = arena_copy_bytes(&g->arena, g->text.len ? g->text.data : "", g->text.len);
    return true;
}

/* The type name from `start`: writes the type of an alias that no program can name. */
static void name_hidden(Graph *g, size_t start) {
    uint32_t i;
    if (g->text.len == start || (start && g->text.data[start - 1] == '.')) return;
    if (!sdk_map_get(&g->hidden_names, sv_make(g->text.data + start, (uint32_t)(g->text.len - start)), &i)) return;
    g->text.len = start;
    text_add(&g->text, g->hidden[i], strlen(g->hidden[i]));
}

static bool read_fragments(SdkJson *j, Graph *g, const char **out) {
    g->text.len = 0;
    if (sdk_json_next(j) != SDK_JSON_ARR) return false;
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_ARR_END) break;
        if (t != SDK_JSON_OBJ) return false;
        const size_t start = g->text.len;
        bool type = false;
        while ((t = sdk_json_next(j)) != SDK_JSON_OBJ_END) {
            if (t != SDK_JSON_KEY) return false;
            bool kind = sv_eq_cstr(sdk_json_text(j), "kind");
            if (!kind && !sv_eq_cstr(sdk_json_text(j), "spelling")) {
                if (!sdk_json_skip(j)) return false;
                continue;
            }
            if (sdk_json_next(j) != SDK_JSON_STR) return false;
            StrView s = sdk_json_text(j);
            if (kind) type = sv_eq_cstr(s, "typeIdentifier");
            else text_add(&g->text, s.ptr, s.len);
        }
        if (type && g->hidden_count) name_hidden(g, start);
    }
    *out = arena_copy_bytes(&g->arena, g->text.len ? g->text.data : "", g->text.len);
    return true;
}

/* One list of swiftGenerics: `names` are the members of an entry in the order they are written. */
static bool read_generic_list(SdkJson *j, Graph *g, const char *word, const char *const names[3]) {
    if (sdk_json_next(j) != SDK_JSON_ARR) return false;
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_ARR_END) return true;
        if (t != SDK_JSON_OBJ) return false;
        const char *values[3] = { "", "", "" };
        while ((t = sdk_json_next(j)) != SDK_JSON_OBJ_END) {
            if (t != SDK_JSON_KEY) return false;
            StrView key = sdk_json_text(j);
            int at = 0;
            while (at < 3 && !sv_eq_cstr(key, names[at])) at++;
            if (at == 3) {
                if (!sdk_json_skip(j)) return false;
                continue;
            }
            t = sdk_json_next(j);
            if (t != SDK_JSON_STR && t != SDK_JSON_NUM) return false;
            values[at] = keep(g, sdk_json_text(j));
        }
        if (g->text.len) text_add(&g->text, ";", 1);
        text_add(&g->text, word, strlen(word));
        for (int i = 0; i < 3; i++) {
            if (i || word[0]) text_add(&g->text, " ", 1);
            text_add(&g->text, values[i], strlen(values[i]));
        }
    }
}

static bool read_generics(SdkJson *j, Graph *g, const char **out) {
    static const char *const params[] = { "name", "depth", "index" }, *const constraints[] = { "kind", "lhs", "rhs" };
    g->text.len = 0;
    if (sdk_json_next(j) != SDK_JSON_OBJ) return false;
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) break;
        if (t != SDK_JSON_KEY) return false;
        StrView key = sdk_json_text(j);
        bool ok = sv_eq_cstr(key, "parameters") ? read_generic_list(j, g, "param", params) :
                  sv_eq_cstr(key, "constraints") ? read_generic_list(j, g, "", constraints) : sdk_json_skip(j);
        if (!ok) return false;
    }
    *out = arena_copy_bytes(&g->arena, g->text.len ? g->text.data : "", g->text.len);
    return true;
}

static bool read_version(SdkJson *j, Graph *g, const char **out) {
    static const char *const names[] = { "major", "minor", "patch" };
    unsigned part[3] = { 0, 0, 0 };
    if (sdk_json_next(j) != SDK_JSON_OBJ) return false;
    for (SdkJsonToken t; (t = sdk_json_next(j)) != SDK_JSON_OBJ_END;) {
        if (t != SDK_JSON_KEY) return false;
        int at = 0;
        while (at < 3 && !sv_eq_cstr(sdk_json_text(j), names[at])) at++;
        if (at == 3 || sdk_json_next(j) != SDK_JSON_NUM) return false;
        StrView n = sdk_json_text(j);
        for (uint32_t i = 0; i < n.len; i++) part[at] = part[at] * 10 + (unsigned)(n.ptr[i] - '0');
    }
    char s[48];
    int n = snprintf(s, sizeof(s), part[2] ? "%u.%u.%u" : "%u.%u", part[0], part[1], part[2]);
    *out = keep(g, sv_make(s, (uint32_t)n));
    return true;
}

/* The entry for the platform, or the one for every platform. */
static bool read_available(SdkJson *j, Graph *g, const char *platform, const char **out) {
    if (sdk_json_next(j) != SDK_JSON_ARR) return false;
    for (SdkJsonToken t; (t = sdk_json_next(j)) != SDK_JSON_ARR_END;) {
        const char *domain = "*", *from = "", *deprecated = "", *obsoleted = "";
        bool never = false, always_deprecated = false;
        if (t != SDK_JSON_OBJ) return false;
        while ((t = sdk_json_next(j)) != SDK_JSON_OBJ_END) {
            if (t != SDK_JSON_KEY) return false;
            StrView key = sdk_json_text(j);
            const char **version = sv_eq_cstr(key, "introduced") ? &from : sv_eq_cstr(key, "deprecated") ? &deprecated :
                                   sv_eq_cstr(key, "obsoleted") ? &obsoleted : NULL;
            bool ok = true;
            if (version) ok = read_version(j, g, version);
            else if (sv_eq_cstr(key, "domain")) {
                ok = sdk_json_next(j) == SDK_JSON_STR;
                if (ok) domain = keep(g, sdk_json_text(j));
            } else if (sv_eq_cstr(key, "isUnconditionallyUnavailable")) never = sdk_json_next(j) == SDK_JSON_TRUE;
            else if (sv_eq_cstr(key, "isUnconditionallyDeprecated")) always_deprecated = sdk_json_next(j) == SDK_JSON_TRUE;
            else ok = sdk_json_skip(j);
            if (!ok) return false;
        }
        if (strcmp(domain, platform) && strcmp(domain, "*")) continue;
        g->text.len = 0;
        const char *parts[][2] = { { domain, "" }, { from[0] ? ", introduced: " : "", from },
            { deprecated[0] ? ", deprecated: " : always_deprecated ? ", deprecated" : "", deprecated },
            { obsoleted[0] ? ", obsoleted: " : "", obsoleted }, { never ? ", unavailable" : "", "" } };
        for (int i = 0; i < 5; i++)
            for (int k = 0; k < 2; k++) text_add(&g->text, parts[i][k], strlen(parts[i][k]));
        *out = arena_copy_bytes(&g->arena, g->text.data, g->text.len);
    }
    return true;
}

static void index_row(Graph *g, uint32_t i) {
    const Row *r = &g->rows[i];
    uint32_t old;
    StrView key = sv_from_cstr(r->usr);
    if (sdk_map_get(&g->by_usr, key, &old) &&
        (is_type_kind(g->rows[old].kind) || !is_type_kind(r->kind))) return;
    sdk_map_put(&g->by_usr, key, i);
}

static bool read_symbol(Job *job, SdkJson *j, Graph *g, uint32_t root) {
    const char *kind = "";
    Row r = { .path = "", .usr = "", .decl = "", .mangled = "", .conformances = "", .generics = "",
              .available = "", .inherits = "", .superclass = "", .root = root };
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) break;
        if (t != SDK_JSON_KEY) return fail(job, "symbol graph: malformed symbol");
        StrView key = sdk_json_text(j);
        bool ok;
        if (sv_eq_cstr(key, "kind")) ok = string_member(j, g, "identifier", &kind);
        else if (sv_eq_cstr(key, "identifier")) ok = string_member(j, g, "precise", &r.usr);
        else if (sv_eq_cstr(key, "pathComponents")) ok = read_path(j, g, &r.path);
        else if (sv_eq_cstr(key, "declarationFragments")) ok = read_fragments(j, g, &r.decl);
        else if (sv_eq_cstr(key, "availability")) ok = read_available(j, g, sdk_target_platform(job->x->target), &r.available);
        else if (sv_eq_cstr(key, "swiftGenerics")) ok = read_generics(j, g, &r.generics);
        else {
            if (sv_eq_cstr(key, "swiftExtension")) r.in_extension = true;
            ok = sdk_json_skip(j);
        }
        if (!ok) return fail(job, "symbol graph: malformed symbol %s", r.usr);
    }
    if (strstr(r.usr, "::SYNTHESIZED::")) return true;   /* a second mention of another symbol */
    const KindName *k = find_kind(sv_from_cstr(kind));
    if (!k) return fail(job, "symbol graph: unknown kind '%s' of %s", kind, r.usr);
    if (!r.usr[0] || !r.path[0]) return fail(job, "symbol graph: symbol without name or identity");
    uint32_t old;
    if (g->in_submodule && sdk_map_get(&g->by_usr, sv_from_cstr(r.usr), &old) && !strcmp(g->rows[old].path, r.path))
        return true;
    r.kind = k->name;
    r.is_static = k->is_static;
    g->rows = grow(g->rows, &g->cap, g->count + 1, sizeof(*g->rows));
    g->rows[g->count] = r;
    index_row(g, g->count++);
    return true;
}

static char *append(Graph *g, const char *list, const char *separator, const char *item) {
    size_t n = strlen(list) + strlen(separator) + strlen(item) + 1;
    char *s = arena_alloc(&g->arena, n, 1);
    snprintf(s, n, "%s%s%s", list, list[0] ? separator : "", item);
    return s;
}

/* `name` is the target with its module when it is not in this graph, "" when it is. */
static void add_conformance(Graph *g, const char *kind, const char *source, const char *target, const char *name) {
    uint32_t i, other;
    if (!sdk_map_get(&g->by_usr, sv_from_cstr(source), &i)) return;    /* of a type in another module */
    Row *r = &g->rows[i];
    r->conformances = append(g, r->conformances, " ", target);
    if (sdk_map_get(&g->by_usr, sv_from_cstr(target), &other)) {
        const Row *o = &g->rows[other];
        name = append(g, g->roots[o->root], ".", o->path);
    }
    if (!name[0]) return;
    if (!strcmp(kind, "inheritsFrom") && !strcmp(r->kind, "class")) r->superclass = name;
    else r->inherits = append(g, r->inherits, " ", name);
}

static bool read_relation(Job *job, SdkJson *j, Graph *g) {
    const char *kind = "", *source = "", *target = "", *name = "";
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) break;
        if (t != SDK_JSON_KEY) return fail(job, "symbol graph: malformed relation");
        StrView key = sdk_json_text(j);
        const char **out = sv_eq_cstr(key, "kind") ? &kind : sv_eq_cstr(key, "source") ? &source :
                           sv_eq_cstr(key, "target") ? &target : sv_eq_cstr(key, "targetFallback") ? &name : NULL;
        if (!out) {
            if (!sdk_json_skip(j)) return fail(job, "symbol graph: malformed relation");
            continue;
        }
        if (sdk_json_next(j) != SDK_JSON_STR) return fail(job, "symbol graph: malformed relation");
        *out = keep(g, sdk_json_text(j));
    }
    if (!strcmp(kind, "conformsTo") || !strcmp(kind, "inheritsFrom"))
        add_conformance(g, kind, source, target, name);
    return true;
}

static bool read_list(Job *job, SdkJson *j, Graph *g, uint32_t root, bool symbols) {
    if (sdk_json_next(j) != SDK_JSON_ARR) return fail(job, "symbol graph: list expected");
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_ARR_END) return true;
        if (t != SDK_JSON_OBJ) return fail(job, "symbol graph: object expected");
        if (!(symbols ? read_symbol(job, j, g, root) : read_relation(job, j, g))) return false;
    }
}

static bool read_graph(Job *job, FILE *f, Graph *g, uint32_t root) {
    SdkJson *j = sdk_json_open(f);
    if (!j) return fail(job, "out of memory");
    bool ok = sdk_json_next(j) == SDK_JSON_OBJ || fail(job, "symbol graph: object expected");
    while (ok) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) break;
        if (t != SDK_JSON_KEY) { ok = fail(job, "symbol graph: incomplete"); break; }
        StrView key = sdk_json_text(j);
        bool symbols = sv_eq_cstr(key, "symbols");
        if (symbols || sv_eq_cstr(key, "relationships")) ok = read_list(job, j, g, root, symbols);
        else ok = sdk_json_skip(j) || fail(job, "symbol graph: malformed");
    }
    sdk_json_close(j);
    return ok;
}

/* "UIKit.symbols.json" and "UIKit@Foundation.symbols.json", which has the members of types of
 * another module. A graph names a type of the module itself without qualification. */
static uint32_t root_of(Graph *g, const char *file) {
    const char *at = strchr(file, '@');
    const char *name = at ? at + 1 : file;
    const char *dot = strchr(name, '.');
    StrView s = sv_make(name, (uint32_t)(dot ? (size_t)(dot - name) : strlen(name)));
    for (uint32_t i = 0; i < g->root_count; i++)
        if (sv_eq_cstr(s, g->roots[i])) return i;
    g->roots = grow(g->roots, &g->root_cap, g->root_count + 1, sizeof(*g->roots));
    g->roots[g->root_count] = keep(g, s);
    return g->root_count++;
}

static int by_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* "UIKit.UIGestureRecognizerSubclass.symbols.json" is of a submodule. */
static bool of_submodule(const Job *job, const char *file) {
    const char *rest = file + strlen(job->module);
    return *rest == '.' && strcmp(rest, ".symbols.json") != 0;
}

static bool read_graph_file(Job *job, Graph *g, const char *file) {
    char *path = join(job->work, "/", file, "");
    FILE *f = fopen(path, "r");
    bool ok = f || fail(job, "%s: %s", path, strerror(errno));
    if (f) {
        ok = read_graph(job, f, g, root_of(g, file));
        fclose(f);
    }
    free(path);
    return ok;
}

/* The graphs of submodules come last: they only add what the others leave out. */
static bool read_graphs(Job *job, Graph *g) {
    DIR *d = opendir(job->work);
    if (!d) return fail(job, "%s: %s", job->work, strerror(errno));
    char **files = NULL;
    uint32_t count = 0, cap = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strstr(e->d_name, ".symbols.json")) continue;
        files = grow(files, &cap, count + 1, sizeof(*files));
        files[count++] = join(e->d_name, "", "", "");
    }
    closedir(d);
    if (count) qsort(files, count, sizeof(*files), by_name);
    bool ok = count > 0 || fail(job, "no symbol graph was written");
    for (int pass = 0; pass < 2; pass++) {
        g->in_submodule = pass == 1;
        for (uint32_t i = 0; ok && i < count; i++)
            if (of_submodule(job, files[i]) == g->in_submodule) ok = read_graph_file(job, g, files[i]);
    }
    for (uint32_t i = 0; i < count; i++) free(files[i]);
    free(files);
    return ok;
}

/* ---- Declarations that both tools leave out ----
 * `free`, `SIGINT` and some aliases are in neither, though a program can use them. The facts table
 * names what the headers have; the compiler is asked about each C name that is not in a graph. One
 * line fails when the name cannot be used, the next one gives an error with its type. */

typedef struct Unseen {
    const char *usr, *name, *type;                       /* the Swift type; NULL: not known */
    SdkForeignKind kind;
    bool unusable, is_optional;                          /* the result is `T?`, not `T!` */
} Unseen;
typedef struct UnseenList { Unseen *items; uint32_t count, cap; } UnseenList;

/* "c:@F@free", "c:@environ", "c:MacTypes.h@T@Fixed", "c:signal.h@99@macro@SIGINT",
 * "c:@Ea@kFirst@kSecond": the C name at the end. */
static const char *c_name_of(const char *usr, SdkForeignKind kind) {
    const char *name = kind == SDK_FOREIGN_TYPEDEF ? strstr(usr, "@T@") :
                       kind == SDK_FOREIGN_CONSTANT ? strstr(usr, "@macro@") :
                       kind == SDK_FOREIGN_ENUM_CASE ? strrchr(usr, '@') : usr + 2;
    if (!name || strncmp(usr, "c:", 2) != 0) return NULL;
    if (kind == SDK_FOREIGN_TYPEDEF) name += 3;
    else if (kind == SDK_FOREIGN_CONSTANT) name += 7;
    else if (kind == SDK_FOREIGN_FUNCTION && !strncmp(name, "@F@", 3)) name += 3;
    else if (kind == SDK_FOREIGN_ENUM_CASE || (kind == SDK_FOREIGN_GLOBAL && name[0] == '@')) name++;
    else return NULL;
    size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
    return n && !name[n] ? name : NULL;
}

static void index_names(const Graph *g, SdkMap *names) {
    for (uint32_t i = 0; i < g->count; i++) {
        const char *path = g->rows[i].path;
        size_t n = strcspn(path, ".(");
        if (path[n] != '.') sdk_map_put(names, sv_make(path, (uint32_t)n), i);
    }
}

static bool read_unseen(Job *job, Graph *g, UnseenList *list) {
    enum { FIELDS = 64 };
    char *path = join(job->x->out, "/", job->module, ".facts.tsv");
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) {
        fprintf(stderr, "%s: no such file: C names that no graph has are not looked for\n", path);
        free(path);
        return true;
    }
    free(path);
    SdkMap names = { 0 };
    index_names(g, &names);
    StrView f[FIELDS];
    int columns = sdk_tsv_row(&t, &g->arena, f, FIELDS);
    bool ok = columns > 2 && sv_eq_cstr(f[0], "#usr") && sv_eq_cstr(f[1], "kind") && sv_eq_cstr(f[2], "flags");
    for (int n; ok && (n = sdk_tsv_row(&t, &g->arena, f, FIELDS)) != 0;) {
        if (n != columns) { ok = false; break; }
        const char *usr = keep(g, f[0]);
        SdkForeignKind kind = (SdkForeignKind)strtoul(keep(g, f[1]), NULL, 10);
        unsigned long flags = strtoul(keep(g, f[2]), NULL, 10);
        const char *name = c_name_of(usr, kind);
        if (!name || (flags & SDK_FOREIGN_UNPROTOTYPED_CALL) || sdk_map_get(&g->by_usr, sv_from_cstr(usr), NULL) ||
            sdk_map_get(&names, sv_from_cstr(name), NULL)) continue;
        list->items = grow(list->items, &list->cap, list->count + 1, sizeof(*list->items));
        list->items[list->count++] = (Unseen){ .usr = usr, .name = name, .kind = kind };
    }
    sdk_tsv_close(&t);
    sdk_map_free(&names);
    return ok || fail(job, "%s.facts.tsv: malformed", job->module);
}

static void write_imports(FILE *f, const Job *job, const Graph *g) {
    fprintf(f, "import %s\n", job->module);
    for (uint32_t i = 0; i < g->explicit.count; i++) fprintf(f, "import %s\n", g->explicit.items[i]);
}

/* Returns the line of the first name. */
static uint32_t write_questions(FILE *f, const Job *job, const Graph *g, const UnseenList *list) {
    write_imports(f, job, g);
    for (uint32_t i = 0; i < list->count; i++) {
        const char *name = list->items[i].name;
        if (list->items[i].kind == SDK_FOREIGN_TYPEDEF)
            fprintf(f, "func P%u(_: `%s`) {}\nlet V%u: Never = (nil as `%s`?)!\n", i, name, i, name);
        else fprintf(f, "func P%u() { _ = `%s` }\nlet V%u: Never = `%s`\n", i, name, i, name);
    }
    return g->explicit.count + 2;
}

/* Its errors are the answers. `load`, unless it is NULL, is a second file: what it imports is loaded, and the
 * client does not see the members that this adds. */
static FILE *ask_compiler(Job *job, char *client, char *load, const char *mode, int *pid) {
    char *tool = join(job->x->toolchain_bin, "/swift-frontend", "", "");
    char *argv[] = { "/bin/sh", "-c", "exec \"$0\" \"$@\" 2>&1", tool, "-typecheck", "-suppress-warnings",
        "-swift-version", (char *)(uintptr_t)mode, "-diagnostic-style", "llvm",
        "-target", (char *)(uintptr_t)job->x->target, "-sdk", (char *)(uintptr_t)job->x->sdk,
        "-module-cache-path", (char *)(uintptr_t)job->x->cache, load ? load : client,
        load ? "-enable-upcoming-feature" : NULL, "MemberImportVisibility", "-primary-file", client, NULL };
    FILE *f = sdk_run_about(job->x, job->module, argv, pid);
    if (!f) fail(job, "%s: %s", tool, strerror(errno));
    free(tool);
    return f;
}

/* "cannot convert value of type 'A' (aka 'B') to" or "'A' is not convertible to". */
static const char *type_in_error(Graph *g, const char *message, bool alias) {
    static const char convert[] = "cannot convert value of type '", aka[] = "' (aka '";
    const char *start = message[0] == '\'' && strstr(message, "' is not convertible to 'Never'") ? message + 1 : NULL;
    if (!strncmp(message, convert, sizeof(convert) - 1)) start = message + sizeof(convert) - 1;
    const char *end = start ? strchr(start, '\'') : NULL;
    if (!end) return NULL;
    if (alias) {                                         /* without `aka` it is no alias, but a type */
        if (strncmp(end, aka, sizeof(aka) - 1) != 0) return NULL;
        start = end + sizeof(aka) - 1;
        end = strchr(start, '\'');
        if (!end) return NULL;
    }
    return keep(g, sv_make(start, (uint32_t)(end - start)));
}

static void read_answers(FILE *f, Graph *g, const char *client, uint32_t first, UnseenList *list) {
    char *line = NULL;
    size_t cap = 0, n = strlen(client);
    while (getline(&line, &cap, f) > 0) {
        if (strncmp(line, client, n) != 0 || line[n] != ':') continue;
        char *end;
        unsigned long at = strtoul(line + n + 1, &end, 10);
        const char *message = strstr(end, ": error: ");
        if (!message || at < first || (at - first) / 2 >= list->count) continue;
        Unseen *u = &list->items[(at - first) / 2];
        if ((at - first) % 2 == 0) u->unusable = true;
        else {
            const char *type = type_in_error(g, message + 9, u->kind == SDK_FOREIGN_TYPEDEF);
            if (type) u->type = type;
        }
    }
    free(line);
}

/* The parameters of `(A, B) -> R`: "_: A, _: B" into `decl`, or "_ a0: A, _ a1: B" when they are to be used.
 * Returns the `)` after them, NULL when there is none. */
static const char *add_params(Text *decl, const char *type, bool named, uint32_t *count) {
    char label[32];
    int depth = 0;
    *count = 0;
    for (const char *p = type; *p; p++) {
        if ((*p == ')' || *p == ']' || (*p == '>' && p[-1] != '-')) && --depth == 0) return *p == ')' ? p : NULL;
        if (p != type) text_add(decl, p, 1);
        if (*p == '(' || *p == '[' || *p == '<') depth++;
        const bool first = p == type && p[1] != ')';
        if (!first && !(*p == ',' && depth == 1)) continue;
        if (named) snprintf(label, sizeof(label), "%s_ a%u:%s", first ? "" : " ", *count, first ? " " : "");
        else snprintf(label, sizeof(label), first ? "_: " : " _:");
        text_add(decl, label, strlen(label));
        ++*count;
    }
    return NULL;
}

static const char *function_type(const Unseen *u) {
    const char *type = strncmp(u->type, "@Sendable ", 10) ? u->type : u->type + 10;
    return type[0] == '(' ? type : NULL;
}

/* `(A, B) -> R` as `func name(_: A, _: B) -> R`, and the path `name(_:_:)`. */
static bool function_row(Graph *g, const Unseen *u, Row *r) {
    const char *type = function_type(u);
    if (!type) return false;
    Text path = { 0 }, decl = { 0 };
    uint32_t count;
    text_add(&path, u->name, strlen(u->name));
    text_add(&path, "(", 1);
    text_add(&decl, "func ", 5);
    text_add(&decl, path.data, path.len);
    const char *end = add_params(&decl, type, false, &count);
    while (end && count--) text_add(&path, "_:", 2);
    text_add(&path, ")", 1);
    if (end) text_add(&decl, end, strlen(end));
    r->path = arena_copy_bytes(&g->arena, path.data, path.len);
    r->decl = arena_copy_bytes(&g->arena, decl.data, decl.len);
    r->kind = "func";
    free(path.data);
    free(decl.data);
    return end != NULL;
}

/* The error of the first question does not tell `T?` from `T!`: only the second can be used as a T. */
static bool asks_unwrap(const Unseen *u) {
    return !u->unusable && u->type && u->kind != SDK_FOREIGN_TYPEDEF && u->type[strlen(u->type) - 1] == '?' &&
           (u->kind != SDK_FOREIGN_FUNCTION || function_type(u));
}

static void write_unwrap(FILE *f, const Unseen *u, uint32_t index) {
    const char *value = u->type;
    uint32_t count = 0;
    Text params = { 0 };
    text_add(&params, "", 0);
    if (u->kind == SDK_FOREIGN_FUNCTION) {
        const char *end = add_params(&params, function_type(u), true, &count);
        value = end ? strstr(end, "-> ") : NULL;
        value = value ? value + 3 : "";
    }
    fprintf(f, "func Q%u(%s) { let _: %.*s = `%s`", index, params.data, (int)strlen(value) - 1, value, u->name);
    if (u->kind == SDK_FOREIGN_FUNCTION) {
        for (uint32_t i = 0; i < count; i++) fprintf(f, "%sa%u", i ? ", " : "(", i);
        fputs(count ? ")" : "()", f);
    }
    fputs(" }\n", f);
    free(params.data);
}

static bool unseen_row(Graph *g, const Unseen *u, Row *r) {
    *r = (Row){ .path = u->name, .usr = u->usr, .mangled = "", .conformances = "", .generics = "", .available = "",
                .inherits = "", .superclass = "", .kind = "typealias" };
    if (u->kind == SDK_FOREIGN_FUNCTION) return function_row(g, u, r);
    if (u->kind == SDK_FOREIGN_TYPEDEF) {
        r->decl = append(g, append(g, "typealias ", "", u->name), " = ", u->type);
        return true;
    }
    r->kind = "var";
    r->decl = append(g, append(g, append(g, "var ", "", u->name), ": ", u->type), "", " { get }");
    return true;
}

static void add_unseen(Job *job, Graph *g, const UnseenList *list) {
    uint32_t root = root_of(g, job->module);
    for (uint32_t i = 0; i < list->count; i++) {
        const Unseen *u = &list->items[i];
        Row r;
        if (u->unusable || !u->type) continue;
        const bool known = u->kind == SDK_FOREIGN_TYPEDEF || u->is_optional || u->type[strlen(u->type) - 1] != '?';
        if (!known || !unseen_row(g, u, &r)) {
            fprintf(stderr, "%s: %s is usable, but its declaration is not known: %s\n", job->module, u->name, u->type);
            continue;
        }
        r.root = root;
        g->rows = grow(g->rows, &g->cap, g->count + 1, sizeof(*g->rows));
        g->rows[g->count] = r;
        index_row(g, g->count++);
    }
}

/* A line without an error: `T!`. One that says that it must be unwrapped: `T?`. Any other error: not known. */
static bool ask_unwrap(Job *job, Graph *g, const char *client, UnseenList *list) {
    uint32_t *item = calloc((size_t)list->count + 1, sizeof(*item)), n = 0;
    uint8_t *said = calloc((size_t)list->count + 1, 1);
    if (!item || !said) { fprintf(stderr, "sdk extract: out of memory\n"); exit(2); }
    for (uint32_t i = 0; i < list->count; i++)
        if (asks_unwrap(&list->items[i])) item[n++] = i;
    FILE *f = n ? fopen(client, "w") : NULL;
    bool ok = !n || f || fail(job, "%s: %s", client, strerror(errno));
    if (f) {
        write_imports(f, job, g);
        for (uint32_t i = 0; i < n; i++) write_unwrap(f, &list->items[item[i]], i);
        ok = fclose(f) == 0 || fail(job, "%s: %s", client, strerror(errno));
    }
    int pid;
    f = ok && n ? ask_compiler(job, (char *)(uintptr_t)client, NULL, "5", &pid) : NULL;
    char *line = NULL;
    size_t cap = 0, len = strlen(client);
    while (f && getline(&line, &cap, f) > 0) {
        unsigned long at = !strncmp(line, client, len) && line[len] == ':' ? strtoul(line + len + 1, NULL, 10) : 0;
        if (!strstr(line, ": error: ") || at < g->explicit.count + 2 || at - g->explicit.count - 2 >= n) continue;
        said[at - g->explicit.count - 2] = strstr(line, "must be unwrapped") ? 1 : 2;
    }
    if (f) sdk_run_end(f, pid);
    ok = ok && (!n || f);
    for (uint32_t i = 0; ok && i < n; i++) {
        Unseen *u = &list->items[item[i]];
        u->is_optional = said[i] == 1;
        if (!said[i]) u->type = append(g, keep(g, sv_make(u->type, (uint32_t)strlen(u->type) - 1)), "", "!");
    }
    free(line);
    free(item);
    free(said);
    return ok;
}

static bool find_unseen(Job *job, Graph *g) {
    UnseenList list = { 0 };
    bool ok = read_unseen(job, g, &list);
    if (ok && list.count) {
        char *client = join(job->work, "/unseen.swift", "", "");
        FILE *f = fopen(client, "w");
        uint32_t first = f ? write_questions(f, job, g, &list) : 0;
        ok = (f && fclose(f) == 0) || fail(job, "%s: %s", client, strerror(errno));
        int pid;
        f = ok ? ask_compiler(job, client, NULL, "5", &pid) : NULL;
        ok = f != NULL;
        if (f) {
            read_answers(f, g, client, first, &list);
            sdk_run_end(f, pid);
            ok = ask_unwrap(job, g, client, &list);
        }
        if (ok) add_unseen(job, g, &list);
        free(client);
    }
    free(list.items);
    return ok;
}

/* ---- Types that no program can name ----
 * The interface can show an alias such as `Darwin.Fixed`, though `Fixed` is not found in a program
 * that imports the module. The type it stands for is written in its place: an alias changes
 * neither types nor symbols. The compiler says which names are not found, and what they are. */

typedef struct Shown { StrView module, name; bool hidden; const char *type; } Shown;
typedef struct ShownList { Shown *items; uint32_t count, cap; } ShownList;

static bool is_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* `i` itself for a number, such as those of a version. */
static size_t name_end(StrView s, size_t i) {
    if (i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9') return i;
    while (i < s.len && is_name_char(s.ptr[i])) i++;
    return i;
}

/* The next `Module.Name` from *at, outside comments and imports. *at gets the end of the name. */
static bool next_shown(StrView s, size_t *at, size_t *start, StrView *module, StrView *name) {
    for (size_t i = *at; i < s.len;) {
        if (i == 0 || s.ptr[i - 1] == '\n') {
            size_t word = i;
            while (word < s.len && s.ptr[word] == ' ') word++;
            StrView line = sv_make(s.ptr + word, (uint32_t)(s.len - word));
            if (sv_starts_with_cstr(line, "//") || sv_starts_with_cstr(line, "import ")) {
                const char *stop = memchr(line.ptr, '\n', line.len);
                i = stop ? (size_t)(stop - s.ptr) + 1 : s.len;
                continue;
            }
        }
        if (name_end(s, i) == i) {
            do i++; while (i < s.len && is_name_char(s.ptr[i - 1]) && is_name_char(s.ptr[i]));
            continue;
        }
        size_t dot = name_end(s, i), end = dot < s.len && s.ptr[dot] == '.' ? name_end(s, dot + 1) : dot;
        if (end > dot + 1 && (i == 0 || (s.ptr[i - 1] != '.' && s.ptr[i - 1] != '`'))) {
            *start = i;
            *module = sv_make(s.ptr + i, (uint32_t)(dot - i));
            *name = sv_make(s.ptr + dot + 1, (uint32_t)(end - dot - 1));
            *at = end;
            return true;
        }
        i = dot;
    }
    return false;
}

static StrView whole_name(StrView module, StrView name) {   /* they are next to each other */
    return sv_make(module.ptr, module.len + 1 + name.len);
}

static void collect_shown(StrView text, SdkMap *index, ShownList *list) {
    size_t at = 0, start;
    StrView module, name;
    while (next_shown(text, &at, &start, &module, &name)) {
        if (sv_eq_cstr(module, "Swift") || sdk_map_get(index, whole_name(module, name), NULL)) continue;
        sdk_map_put(index, whole_name(module, name), list->count);
        list->items = grow(list->items, &list->cap, list->count + 1, sizeof(*list->items));
        list->items[list->count++] = (Shown){ .module = module, .name = name };
    }
}

/* Four lines for each name, after the imports. The text also has names such as `Data.Element` and words
 * with dots in messages: those do not start with a module and are not asked about. Returns the line of the first. */
static uint32_t write_names(FILE *f, const Job *job, const ShownList *list) {
    SdkMap modules = { 0 };
    uint32_t line = 2;
    fprintf(f, "import %s\n", job->module);
    for (uint32_t i = 0; i < list->count; i++) {
        StrView m = list->items[i].module;
        if (sdk_map_get(&modules, m, NULL)) continue;
        sdk_map_put(&modules, m, i);
        fprintf(f, "#if canImport(%.*s)\nimport %.*s\n#endif\n", (int)m.len, m.ptr, (int)m.len, m.ptr);
        line += 3;
    }
    sdk_map_free(&modules);
    for (uint32_t i = 0; i < list->count; i++) {
        StrView m = list->items[i].module, n = list->items[i].name;
        fprintf(f, "#if canImport(%.*s)\nfunc P%u(_: `%.*s`) {}\n", (int)m.len, m.ptr, i, (int)n.len, n.ptr);
        fprintf(f, "let V%u: Never = (nil as %.*s.`%.*s`?)!\n#endif\n", i, (int)m.len, m.ptr, (int)n.len, n.ptr);
    }
    return line;
}

static void read_hidden(FILE *f, Graph *g, const char *client, uint32_t first, ShownList *list) {
    char *line = NULL;
    size_t cap = 0, n = strlen(client);
    while (getline(&line, &cap, f) > 0) {
        if (strncmp(line, client, n) != 0 || line[n] != ':') continue;
        char *end;
        unsigned long at = strtoul(line + n + 1, &end, 10);
        const char *message = strstr(end, ": error: ");
        if (!message || at < first || (at - first) / 4 >= list->count) continue;
        Shown *s = &list->items[(at - first) / 4];
        if ((at - first) % 4 == 1) s->hidden = strstr(message, "cannot find type '") != NULL;
        else if (!s->type) s->type = type_in_error(g, message + 9, true);
    }
    free(line);
}

/* Keeps the hidden names for the declaration texts of the symbol graph. */
static void keep_hidden(const Job *job, Graph *g, const ShownList *list) {
    for (uint32_t i = 0; i < list->count; i++) {
        const Shown *s = &list->items[i];
        if (!s->hidden || !s->type) continue;
        const char *type = strstr(s->type, "->") ? append(g, append(g, "(", "", s->type), "", ")") : s->type;
        g->hidden = grow(g->hidden, &g->hidden_cap, g->hidden_count + 1, sizeof(*g->hidden));
        g->hidden[g->hidden_count] = type;
        sdk_map_put(&g->hidden_names, sv_from_cstr(keep(g, s->name)), g->hidden_count++);
        fprintf(stderr, "%s: no program can name %.*s.%.*s, written as %s\n", job->module, (int)s->module.len,
                s->module.ptr, (int)s->name.len, s->name.ptr, type);
    }
}

static bool write_without_hidden(Job *job, const Graph *g, StrView text, const SdkMap *index, const ShownList *list,
                                 const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return fail(job, "%s: %s", path, strerror(errno));
    size_t at = 0, start, done = 0;
    uint32_t i, k, uses = 0;
    StrView module, name;
    while (next_shown(text, &at, &start, &module, &name)) {
        if (!sdk_map_get(index, whole_name(module, name), &i) || !list->items[i].hidden || !list->items[i].type ||
            !sdk_map_get(&g->hidden_names, name, &k)) continue;
        fwrite(text.ptr + done, 1, start - done, f);
        fputs(g->hidden[k], f);
        done = at;
        uses++;
    }
    fwrite(text.ptr + done, 1, text.len - done, f);
    fprintf(stderr, "%s: %u uses of names that no program can name\n", job->module, uses);
    bool ok = !ferror(f);
    return (fclose(f) == 0 && ok) || fail(job, "%s: %s", path, strerror(errno));
}

static bool ask_names(Job *job, Graph *g, ShownList *list) {
    char *client = join(job->work, "/names.swift", "", "");
    FILE *f = fopen(client, "w");
    uint32_t first = f ? write_names(f, job, list) : 0;
    bool ok = (f && fclose(f) == 0) || fail(job, "%s: %s", client, strerror(errno));
    int pid;
    f = ok ? ask_compiler(job, client, NULL, "5", &pid) : NULL;
    if (f) {
        read_hidden(f, g, client, first, list);
        sdk_run_end(f, pid);
    }
    free(client);
    return f != NULL;
}

/* Rewrites the interface at `path`. */
static bool replace_hidden(Job *job, Graph *g, const char *path) {
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) return fail(job, "%s: cannot read", path);
    StrView text = sv_make(t.text, (uint32_t)t.size);
    SdkMap index = { 0 };
    ShownList list = { 0 };
    bool ok = t.size < UINT32_MAX || fail(job, "%s: too large", path);
    if (ok) collect_shown(text, &index, &list);
    ok = ok && (!list.count || ask_names(job, g, &list));
    if (ok) keep_hidden(job, g, &list);
    if (ok && g->hidden_count) {
        char *tmp = join(path, ".named", "", "");
        ok = write_without_hidden(job, g, text, &index, &list, tmp) &&
             (rename(tmp, path) == 0 || fail(job, "%s: %s", path, strerror(errno)));
        free(tmp);
    }
    sdk_tsv_close(&t);
    sdk_map_free(&index);
    free(list.items);
    return ok;
}

/* ---- Origin ---- */

/* A Swift declaration that Objective-C can see has a Clang identity too: "c:@M@..." or "c:@CM@..."
 * name its module, and "c:(cm)..." is a function that Swift gives a C name. */
static bool is_header_usr(const char *usr) {
    return !strncmp(usr, "c:", 2) && strncmp(usr, "c:@M@", 5) && strncmp(usr, "c:@CM@", 6) && strncmp(usr, "c:(", 3);
}

static bool from_overlay(const Graph *g, const SdkMap *paths, const Row *r) {
    if (strncmp(r->usr, "s:So", 4) != 0 && strncmp(r->usr, "s:SC", 4) != 0) return true;
    if (!strncmp(r->usr, "s:SC", 4)) return false;       /* an error type that importing makes */
    if (r->in_extension) return true;
    const char *open = strchr(r->path, '(');
    const char *dot = NULL;
    for (const char *p = r->path; *p && p != open; p++)
        if (*p == '.') dot = p;
    uint32_t parent;
    return dot && sdk_map_get(paths, sv_make(r->path, (uint32_t)(dot - r->path)), &parent) &&
           g->rows[parent].origin == FROM_SWIFT;
}

static int by_length(const void *a, const void *b) {
    const Row *p = a, *q = b;
    size_t x = strlen(p->path), y = strlen(q->path);
    if (x != y) return x < y ? -1 : 1;
    int c = strcmp(p->path, q->path);
    return c ? c : strcmp(p->usr, q->usr);
}

/* A Swift class can be in a generated header as well: "c:@M@Kit@objc(cs)KView" and
 * "c:objc(cs)KView" are the same declaration then. */
static void find_twins(Graph *g, SdkMap *twins) {
    for (uint32_t i = 0; i < g->count; i++) {
        const char *usr = g->rows[i].usr;
        const bool category = !strncmp(usr, "c:@CM@", 6);
        if (!category && strncmp(usr, "c:@M@", 5) != 0) continue;
        const char *rest = strstr(usr + (category ? 6 : 5), category ? "@@" : "@");
        if (!rest) continue;
        const char *key = append(g, "c:", "", rest + (category ? 2 : 1));
        sdk_map_put(twins, sv_from_cstr(key), i);
    }
}

/* The twin of a type has the same name, and that of a member is in a type of the same name; its own
 * can differ, as the header's method is also seen as an async one. With `__X` for `X` the header has
 * a declaration of its own. */
static bool has_twin(const Graph *g, const SdkMap *twins, const Row *r) {
    uint32_t at;
    if (!sdk_map_get(twins, sv_from_cstr(r->usr), &at)) return false;
    size_t n = strcspn(r->path, ".(");
    return !strncmp(g->rows[at].path, r->path, n) && strcspn(g->rows[at].path, ".(") == n;
}

/* A header declaration has a Clang identity. One that importing adds to a type has a mangled
 * one, like the declarations of the overlay, but is neither in an extension nor in a type of
 * the overlay. */
static void find_origins(Graph *g) {
    if (g->count) qsort(g->rows, g->count, sizeof(*g->rows), by_length);   /* parents first */
    SdkMap paths = { 0 }, twins = { 0 };
    find_twins(g, &twins);
    for (uint32_t i = 0; i < g->count; i++) {
        Row *r = &g->rows[i];
        r->origin = has_twin(g, &twins, r) ? FROM_SWIFT : is_header_usr(r->usr) ? FROM_CLANG :
                    !strncmp(r->usr, "c:", 2) || from_overlay(g, &paths, r) ? FROM_SWIFT : FROM_IMPORT;
        if (is_type_kind(r->kind)) sdk_map_put(&paths, sv_from_cstr(r->path), i);
    }
    sdk_map_free(&paths);
    sdk_map_free(&twins);
}

/* ---- Mangled names ---- */

static bool has_word(const char *list, const char *word) {
    size_t n = strlen(word);
    for (const char *p = list; (p = strstr(p, word)); p += n)
        if ((p == list || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return true;
    return false;
}

/* An alias shows the mangled type. The members that importing adds are not in the graph: a
 * function that uses them shows their identity. */
static void write_type(FILE *f, const Graph *g, const Row *r, uint32_t index) {
    fprintf(f, "typealias T%u = %s%s::", index, strcmp(r->kind, "protocol") ? "" : "any ",
            g->roots[r->root]);
    for (const char *p = r->path; *p;) {
        size_t n = strcspn(p, ".");
        fprintf(f, "`%.*s`%s", (int)n, p, p[n] ? "." : "");
        p += n + (p[n] != 0);
    }
    fputc('\n', f);
    if (!strcmp(r->kind, "enum") || has_word(r->conformances, "s:SY"))
        fprintf(f, "func R%u(_ v: T%u) { _ = v.rawValue; _ = T%u(rawValue: v.rawValue) }\n", index, index, index);
    if (r->origin == FROM_IMPORT) fprintf(f, "func R%u(_ v: T%u) { _ = v._nsError }\n", index, index);
}

/* The graph tool finds out only for some of the classes that they are Sendable, and not for the same
 * ones each time. The compiler gives a message where one is not. */
static bool asks_sendable(const Row *r) {
    return r->origin == FROM_CLANG && !strcmp(r->kind, "class") && !r->generics[0];
}

static void write_sendable(FILE *f, const Graph *g) {
    fputs("func needSendable<T: Sendable>(_: T.Type) {}\n", f);
    for (uint32_t i = 0; i < g->count; i++)
        if (asks_sendable(&g->rows[i])) fprintf(f, "func S%u() { needSendable(T%u.self) }\n", i, i);
}

static const char *without_word(Graph *g, const char *list, const char *word) {
    size_t n = strlen(word);
    for (const char *p = list; (p = strstr(p, word)); p += n) {
        if ((p != list && p[-1] != ' ') || (p[n] && p[n] != ' ')) continue;
        const char *rest = p + n + (p[n] != 0);
        StrView before = sv_make(list, (uint32_t)(p - list));
        if (!rest[0] && before.len) before.len--;
        return append(g, keep(g, before), "", rest);
    }
    return list;
}

static void set_word(Graph *g, const char **list, const char *word, bool on) {
    *list = without_word(g, *list, word);
    if (on) *list = append(g, *list, " ", word);
}

/* `said` has per row: 1 not Sendable, 2 another error. */
static void set_sendable(Graph *g, uint32_t count, const uint8_t *said) {
    for (uint32_t i = 0; i < count; i++) {
        Row *r = &g->rows[i];
        if (!asks_sendable(r) || !r->found || said[i] > 1) continue;
        set_word(g, &r->conformances, "s:s8SendableP", !said[i]);
        set_word(g, &r->conformances, "s:s16SendableMetatypeP", !said[i]);
        set_word(g, &r->inherits, "Swift.Sendable", !said[i]);
        set_word(g, &r->inherits, "Swift.SendableMetatype", !said[i]);
    }
}

/* The errors and warnings of the lines from `first`, one line for each class that was asked about. */
static bool read_sendable(Job *job, Graph *g, const char *errors, const char *client, uint32_t first, uint32_t count) {
    FILE *f = fopen(errors, "r");
    if (!f) return fail(job, "%s: %s", errors, strerror(errno));
    uint8_t *said = calloc((size_t)count + 1, 1);
    uint32_t *row = calloc((size_t)count + 1, sizeof(*row)), n = 0;
    if (!said || !row) { fprintf(stderr, "sdk extract: out of memory\n"); exit(2); }
    for (uint32_t i = 0; i < count; i++)
        if (asks_sendable(&g->rows[i])) row[n++] = i;
    char *line = NULL;
    size_t cap = 0, len = strlen(client);
    while (getline(&line, &cap, f) > 0) {
        if (strncmp(line, client, len) != 0 || line[len] != ':') continue;
        unsigned long at = strtoul(line + len + 1, NULL, 10);
        const bool error = strstr(line, ": error: ") != NULL, warning = strstr(line, ": warning: ") != NULL;
        if ((!error && !warning) || at < first || at - first >= n) continue;
        if (strstr(line, "'Sendable'")) said[row[at - first]] = 1;
        else if (error && !said[row[at - first]]) said[row[at - first]] = 2;
    }
    set_sendable(g, count, said);
    free(line);
    free(said);
    free(row);
    fclose(f);
    return true;
}

/* `first` gets the line of the first question. */
static bool write_client(Job *job, const Graph *g, const char *path, uint32_t *first) {
    FILE *f = fopen(path, "w");
    if (!f) return fail(job, "%s: %s", path, strerror(errno));
    fprintf(f, "import %s\n", job->module);
    *first = g->explicit.count + 3;
    for (uint32_t i = 0; i < g->root_count; i++)
        if (strcmp(g->roots[i], job->module) && strcmp(g->roots[i], "Swift")) {
            fprintf(f, "import %s\n", g->roots[i]);
            ++*first;
        }
    for (uint32_t i = 0; i < g->explicit.count; i++) fprintf(f, "import %s\n", g->explicit.items[i]);
    write_sendable(f, g);
    for (uint32_t i = 0; i < g->count; i++)
        if (g->rows[i].origin != FROM_SWIFT && is_type_kind(g->rows[i].kind))
            write_type(f, g, &g->rows[i], i);
    return fclose(f) == 0 || fail(job, "%s: %s", path, strerror(errno));
}

/* The type of an alias, "$sSo6UIViewCD", without the D that ends a type; a protocol is written
 * as the type of its values, "$sSo9NSCopying_pD". An unknown one is "$sXeD". */
static const char *nominal_part(Graph *g, const char *type, bool is_protocol) {
    size_t n = strlen(type);
    if (n < 4 || type[n - 1] != 'D' || !strcmp(type, "$sXeD")) return "";
    n--;
    if (!is_protocol) {
        const char *args = strstr(type, "Cy");           /* generic parameters of a class */
        if (args && type[n - 1] == 'G') n = (size_t)(args - type) + 1;
        return arena_copy_bytes(&g->arena, type, n);
    }
    if (type[n - 1] != 'p' || type[n - 2] != '_') return "";
    char *s = arena_copy_bytes(&g->arena, type, n - 1);
    s[n - 2] = 'P';
    return s;
}

/* Is `name` one of the parts of "c:@S@AudioUnitEvent@U@AudioUnitUtilities.h@4423", or the last one? */
static bool names_part(const char *usr, StrView name, bool last) {
    for (const char *p = usr, *end; *p; p = *end ? end + 1 : end) {
        end = p + strcspn(p, "@)");
        if (sv_eq(sv_make(p, (uint32_t)(end - p)), name) && (!*end || !last)) return true;
    }
    return false;
}

static const char *no_param(const void *context, uint32_t depth, uint32_t index) {
    (void)context; (void)depth; (void)index;
    return NULL;
}

/* Is the type that the compiler found for the name of this row the one that the row is about? The identity
 * of a Swift type is its mangled name. A type of C has the module __C, its name of C, and a letter at the end:
 * C class, P protocol, V a record or enum with a tag, a what only a typedef names. Records without a name follow
 * what they are in. A class of the Swift part can have an interface in a header too: `@objc(KView) class __KView`. */
static bool fits_usr(Graph *g, const Row *r, const char *type, const char *mangled) {
    const char *usr = r->usr, *why;
    if (!strncmp(usr, "s:", 2)) return !strcmp(mangled + 2, usr + 2);
    if (strncmp(usr, "c:", 2) != 0) return true;
    const bool protocol = !strcmp(r->kind, "protocol");
    const SdkParamNames params = { .name = no_param };
    const AstType *t = sdk_demangle_type(&g->arena, sv_from_cstr(protocol ? type : mangled), &params, &why), *in = NULL;
    if (t && t->kind == TYPE_EXISTENTIAL) t = t->as.unary.inner;
    const char *letters = strstr(usr, "objc(cs)") ? "C" : strstr(usr, "objc(pl)") ? "P" : strstr(usr, "@T@") ? "a" : "Va";
    bool nested = false;
    for (; t && t->kind == TYPE_NAMED && t->as.named.base; t = t->as.named.base) {
        nested = in != NULL;
        in = t;
    }
    if (!t || t->kind != TYPE_NAMED || !in) return false;
    StrView module = t->as.named.name.name, name = in->as.named.name.name;
    if (sv_eq_cstr(module, "__C"))
        return names_part(usr, name, !nested) && (nested || strchr(letters, mangled[strlen(mangled) - 1]));
    return !nested && !strcmp(r->kind, "class") && sv_eq_cstr(module, g->roots[r->root]) && sv_eq_cstr(name, r->path);
}

static bool read_alias_name(SdkJson *j, Graph *g, const char **name) {
    if (sdk_json_next(j) != SDK_JSON_OBJ) return false;
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) return true;
        if (t != SDK_JSON_KEY) return false;
        bool base = sv_eq_cstr(sdk_json_text(j), "base_name");
        if (!(base ? string_member(j, g, "name", name) : sdk_json_skip(j))) return false;
    }
}

/* Identities of the members that a function of the client uses. */
typedef struct Uses { const char *raw, *raw_type, *init, *ns_error; } Uses;

/* Reads the value that starts with the next token and keeps the references in it. */
static bool read_uses(SdkJson *j, Graph *g, Uses *u) {
    int depth = 0;
    const char *base = "";
    enum { OTHER, BASE, USR, TYPE } key = OTHER;
    do {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_END || t == SDK_JSON_ERROR) return false;
        if (t == SDK_JSON_OBJ || t == SDK_JSON_ARR) depth++;
        else if (t == SDK_JSON_OBJ_END || t == SDK_JSON_ARR_END) depth--;
        else if (t == SDK_JSON_KEY) {
            StrView s = sdk_json_text(j);
            key = sv_eq_cstr(s, "base_name") ? BASE : sv_eq_cstr(s, "decl_usr") ? USR :
                  sv_eq_cstr(s, "type_usr") ? TYPE : OTHER;
            continue;
        } else if (t == SDK_JSON_STR && key == BASE) {
            base = keep(g, sdk_json_text(j));
        } else if (t == SDK_JSON_STR && key == USR) {
            const char **use = !strcmp(base, "rawValue") ? &u->raw : !strcmp(base, "init") ? &u->init :
                   !strcmp(base, "_nsError") ? &u->ns_error : NULL;
            if (use && !*use) *use = keep(g, sdk_json_text(j));
        } else if (t == SDK_JSON_STR && key == TYPE && !strcmp(base, "rawValue") && !u->raw_type)
            u->raw_type = keep(g, sdk_json_text(j));
        key = OTHER;
    } while (depth > 0);
    return true;
}

static void add_member(Graph *g, uint32_t type, const char *member, const char *kind, const char *usr, const char *decl) {
    uint32_t known;
    if (!usr || !usr[0] || sdk_map_get(&g->by_usr, sv_from_cstr(usr), &known)) return;
    if (strncmp(usr, "s:So", 4) && strncmp(usr, "s:SC", 4)) return;    /* one that a protocol gives */
    g->rows = grow(g->rows, &g->cap, g->count + 1, sizeof(*g->rows));
    const Row *t = &g->rows[type];
    g->rows[g->count++] = (Row){ .path = append(g, t->path, ".", member), .kind = kind, .usr = usr, .decl = decl,
        .mangled = "", .conformances = "", .generics = "", .available = "", .inherits = "", .superclass = "",
        .root = t->root, .origin = FROM_IMPORT };
}

/* "$ss6UInt32VD" is UInt32 and "$sSiD" is Int; "" for a type that is neither. */
static const char *plain_type(Graph *g, const char *type) {
    static const char *const known[][2] = { { "$sSiD", "Int" }, { "$sSuD", "UInt" } };
    for (int i = 0; i < 2; i++)
        if (!strcmp(type, known[i][0])) return known[i][1];
    if (strncmp(type, "$ss", 3) != 0) return "";
    char *end;
    unsigned long n = strtoul(type + 3, &end, 10);
    return n && strlen(end) == n + 2 && !strcmp(end + n, "VD") ? keep(g, sv_make(end, (uint32_t)n)) : "";
}

/* The graph has no member of a plain C enum. */
static void add_raw_members(Graph *g, uint32_t type, const Uses *u) {
    const char *raw = u->raw_type && !strcmp(g->rows[type].kind, "struct") ? plain_type(g, u->raw_type) : "";
    uint32_t known;
    const char *init = "", *value = "";
    if (raw[0] && u->init && !sdk_map_get(&g->by_usr, sv_from_cstr(u->init), &known)) {
        init = append(g, append(g, "init(rawValue: ", "", raw), "", ")");
        value = append(g, "var rawValue: ", "", raw);
    }
    add_member(g, type, "rawValue", "var", u->raw, value);
    add_member(g, type, "init(rawValue:)", "init", u->init, init);
    add_member(g, type, "_nsError", "var", u->ns_error, "");
}

static bool read_alias(Job *job, SdkJson *j, Graph *g, uint32_t types) {
    const char *name = "", *type = "";
    Uses u = { 0 };
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) break;
        if (t != SDK_JSON_KEY) return fail(job, "tree dump: malformed");
        StrView key = sdk_json_text(j);
        bool ok = true;
        if (sv_eq_cstr(key, "name")) ok = read_alias_name(j, g, &name);
        else if (sv_eq_cstr(key, "type")) {
            ok = sdk_json_next(j) == SDK_JSON_STR;
            if (ok) type = keep(g, sdk_json_text(j));
        } else ok = sv_eq_cstr(key, "body") ? read_uses(j, g, &u) : sdk_json_skip(j);
        if (!ok) return fail(job, "tree dump: malformed");
    }
    if (name[0] != 'T' && name[0] != 'R' && name[0] != 'I') return true;
    char *end;
    unsigned long i = strtoul(name + 1, &end, 10);
    if (*end || i >= types) return fail(job, "tree dump: unexpected name %s", name);
    if (name[0] == 'R') {
        add_raw_members(g, (uint32_t)i, &u);
        return true;
    }
    Row *r = &g->rows[i];
    if (name[0] == 'I') {
        if (!u.init || !u.init[0]) return fail(job, "%s: the compiler does not say which init it is", r->path);
        r->usr = u.init;
        return true;
    }
    const char *mangled = nominal_part(g, type, !strcmp(r->kind, "protocol"));
    r->found = mangled[0] && fits_usr(g, r, type, mangled);
    if (r->found) r->mangled = mangled;
    else if (mangled[0]) r->other = mangled;
    return true;
}

static bool read_aliases(Job *job, FILE *f, Graph *g, uint32_t types) {
    SdkJson *j = sdk_json_open(f);
    if (!j) return fail(job, "out of memory");
    bool ok = sdk_json_next(j) == SDK_JSON_OBJ || fail(job, "tree dump: object expected");
    while (ok) {
        SdkJsonToken t = sdk_json_next(j);
        if (t == SDK_JSON_OBJ_END) break;
        if (t != SDK_JSON_KEY) { ok = fail(job, "tree dump: incomplete"); break; }
        if (!sv_eq_cstr(sdk_json_text(j), "items")) {
            ok = sdk_json_skip(j) || fail(job, "tree dump: malformed");
            continue;
        }
        ok = sdk_json_next(j) == SDK_JSON_ARR || fail(job, "tree dump: list expected");
        while (ok && (t = sdk_json_next(j)) != SDK_JSON_ARR_END)
            ok = t == SDK_JSON_OBJ ? read_alias(job, j, g, types) : fail(job, "tree dump: malformed");
    }
    sdk_json_close(j);
    return ok;
}

static FILE *dump_tree(Job *job, char *client, char *load, char *errors, const char *mode, int *pid) {
    char *tool = join(job->x->toolchain_bin, "/swift-frontend", "", "");
    char *argv[] = { "/bin/sh", "-c", "e=$1; shift; exec \"$@\" 2>\"$e\"", "sh", errors, tool,
        "-dump-ast", "-dump-ast-format", "json", "-swift-version", (char *)(uintptr_t)mode, "-strict-concurrency=complete",
        "-diagnostic-style", "llvm", "-module-name", "SdkClient", "-target", (char *)(uintptr_t)job->x->target,
        "-sdk", (char *)(uintptr_t)job->x->sdk, "-module-cache-path",
        (char *)(uintptr_t)job->x->cache, load ? load : client,
        load ? "-enable-upcoming-feature" : NULL, "MemberImportVisibility", "-primary-file", client, NULL };
    FILE *f = sdk_run_about(job->x, job->module, argv, pid);
    if (!f) fail(job, "%s: %s", tool, strerror(errno));
    free(tool);
    return f;
}

/* A type that the client cannot name gives an error there and an empty column here, so the
 * exit status says nothing. */
static bool ask_types(Job *job, Graph *g, uint32_t count, const char *mode) {
    char *client = join(job->work, "/client.swift", "", ""), *errors = join(job->work, "/client.errors", "", "");
    uint32_t first = 0;
    for (uint32_t i = 0; i < count; i++) g->rows[i].found = false;
    int pid;
    FILE *f = write_client(job, g, client, &first) ? dump_tree(job, client, NULL, errors, mode, &pid) : NULL;
    bool ok = f != NULL;
    if (f) {
        ok = read_aliases(job, f, g, count);
        sdk_run_end(f, pid);
        ok = ok && read_sendable(job, g, errors, client, first, count);
    }
    free(client);
    free(errors);
    return ok;
}

/* The two tools show the names of mode 5. A header can give a type another name in mode 6, and the plain
 * name may then be that of a type of another module. Mode 6 finds members of classes that are only declared
 * forward, and its answers about Sendable are the ones without exceptions, so they replace those of mode 5. */
static bool find_mangled(Job *job, Graph *g) {
    const uint32_t count = g->count;                     /* rows are added while reading */
    if (!ask_types(job, g, count, "5") || !ask_types(job, g, count, "6")) return false;
    for (uint32_t i = 0; i < count; i++) {
        const Row *r = &g->rows[i];
        if (r->other && !r->mangled[0])
            fprintf(stderr, "%s: %s: %s is of another declaration than %s\n", job->module, r->path, r->other, r->usr);
    }
    return true;
}

/* ---- CGFloat ----
 * The compiler takes the typedef CGFloat for the Swift type only when CoreGraphics is loaded, and for Double
 * when it is not. The headers of the module that declares the Swift type do not load it, so the tools show Double
 * there, but nearly each program loads it. The compiler is asked again, with CoreGraphics. */
#define CGFLOAT_USR "s:14CoreFoundation7CGFloatV"

/* The next word Double or CGFloat from *at, as a whole word. */
static bool next_float(const char *s, size_t *at, bool *is_cg) {
    for (size_t i = *at; s[i]; i++) {
        *is_cg = !strncmp(s + i, "CGFloat", 7);
        const size_t n = *is_cg ? 7 : 6;
        if ((!*is_cg && strncmp(s + i, "Double", 6)) || is_name_char(s[i + n]) || (i && is_name_char(s[i - 1]))) continue;
        *at = i;
        return true;
    }
    return false;
}

/* `text` with the types that `type` has at the same places; NULL when they do not have as many. */
static const char *retyped(Graph *g, const char *text, const char *type, bool full) {
    static const char swift[] = "Swift.";
    Text out = { 0 };
    size_t i = 0, k = 0, done = 0;
    bool old, cg = false;
    while (next_float(text, &i, &old)) {
        if (!next_float(type, &k, &cg)) { free(out.data); return NULL; }
        size_t end = i + (old ? 7 : 6);
        if (cg && !old) {
            const bool prefix = full && i >= 6 && !memcmp(text + i - 6, swift, 6);
            text_add(&out, text + done, i - done - (prefix ? 6 : 0));
            if (prefix) text_add(&out, "CoreFoundation.", 15);
            text_add(&out, "CGFloat", 7);
            done = end;
        }
        i = end;
        k += cg ? 7 : 6;
    }
    text_add(&out, text + done, strlen(text + done));
    const char *result = next_float(type, &k, &cg) ? NULL : arena_copy_bytes(&g->arena, out.data, out.len);
    free(out.data);
    return result;
}

static bool asks_float(const Row *r) {
    size_t at = 0;
    bool cg;
    return r->origin != FROM_SWIFT && !is_type_kind(r->kind) && strcmp(r->kind, "typealias") && next_float(r->decl, &at, &cg);
}

/* "`CGPoint`.`x`", "`CGPoint`.init(x:y:)" */
static void write_path(FILE *f, const char *path) {
    while (*path) {
        size_t n = strcspn(path, ".("), rest = path[n] == '(' ? strlen(path + n) : 0;
        const bool init = n == 4 && !strncmp(path, "init", 4);
        fprintf(f, init ? "%.*s%.*s" : "`%.*s`%.*s", (int)n, path, (int)rest, path + n);
        path += n + rest;
        if (*path == '.') fputc(*path++, f);
    }
}

/* The dot before the last name of a path. */
static const char *last_dot(const char *path) {
    const char *dot = NULL;
    for (const char *p = path; *p && *p != '('; p++) if (*p == '.') dot = p;
    return dot;
}

static void write_value(FILE *f, Graph *g, const Row *r, const char *name, uint32_t index, const char *type) {
    const char *dot = last_dot(r->path);
    const bool member = dot && !strchr(dot, '(') && !r->is_static;
    fprintf(f, "func %s%u(", name, index);
    if (member) {
        fputs("_ x: ", f);
        write_path(f, keep(g, sv_make(r->path, (uint32_t)(dot - r->path))));
    }
    fprintf(f, ") { let _: %s = ", type);
    if (member) fprintf(f, "x.`%s`", dot + 1); else write_path(f, r->path);
    fputs(" }\n", f);
}

static void read_floats(FILE *f, Graph *g, const char *client, const uint32_t *asked, uint32_t count, const char **types) {
    char *line = NULL;
    size_t cap = 0, n = strlen(client);
    while (getline(&line, &cap, f) > 0) {
        const char *message = strstr(line, ": error: ");
        if (strncmp(line, client, n) != 0 || line[n] != ':' || !message) continue;
        unsigned long at = strtoul(line + n + 1, NULL, 10);
        const char *type = at >= 2 && at - 2 < count ? type_in_error(g, message + 9, false) : NULL;
        if (type) types[asked[at - 2]] = type;
    }
    free(line);
}

static FILE *open_client(Job *job, const char *client, const char *module) {
    FILE *f = fopen(client, "w");
    if (f) fprintf(f, "import %s\n", module);
    else fail(job, "%s: %s", client, strerror(errno));
    return f;
}

/* The identity of an init that importing adds has the types of its parameters. */
static bool ask_inits(Job *job, Graph *g, char *client, char *load, const char **types) {
    FILE *f = open_client(job, client, job->module);
    if (!f) return false;
    for (uint32_t i = 0; i < g->count; i++)
        if (types[i] && !strcmp(g->rows[i].kind, "init")) write_value(f, g, &g->rows[i], "I", i, types[i]);
    if (fclose(f) != 0) return fail(job, "%s: %s", client, strerror(errno));
    char *errors = join(client, ".errors", "", "");
    int pid;
    f = dump_tree(job, client, load, errors, "5", &pid);
    bool ok = f && read_aliases(job, f, g, g->count);
    if (f) sdk_run_end(f, pid);
    free(errors);
    return ok;
}

/* "    public var x: Swift.Double" is the declaration `var x: Double`. */
static const char *plain_line(Graph *g, StrView line) {
    Text out = { 0 };
    size_t i = 0;
    while (i < line.len && line.ptr[i] == ' ') i++;
    if (line.len - i > 7 && !memcmp(line.ptr + i, "public ", 7)) i += 7;
    text_add(&out, "", 0);
    while (i < line.len) {
        size_t end = i;
        while (end < line.len && is_name_char(line.ptr[end])) end++;
        if (end == i) end++;
        else if (end + 1 < line.len && line.ptr[end] == '.' && is_name_char(line.ptr[end + 1])) { i = end + 1; continue; }
        text_add(&out, line.ptr + i, end - i);
        i = end;
    }
    const char *s = arena_copy_bytes(&g->arena, out.data, out.len);
    free(out.data);
    return s;
}

/* The name in "struct CGPoint : ... {"; "" when the line opens something else. */
static const char *opened_type(Graph *g, const char *plain) {
    static const char *const words[] = { "struct ", "class ", "enum ", "protocol ", "extension " };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        const char *at = strstr(plain, words[i]);
        if (!at || (at != plain && at[-1] != ' ')) continue;
        at += strlen(words[i]);
        size_t n = 0;
        while (is_name_char(at[n])) n++;
        return keep(g, sv_make(at, (uint32_t)n));
    }
    return "";
}

typedef struct Retype { SdkMap lines; const char **types; uint32_t uses; } Retype;

static const char *line_key(Graph *g, const char *path, const char *plain) {
    return append(g, append(g, "|", "", path), "|", plain);
}

static void write_floats(Graph *g, StrView text, Retype *t, FILE *f) {
    Names path = { 0 };                                  /* the paths of the open types */
    bool comment = false;
    const char *in = "";
    for (size_t i = 0, end; i < text.len; i = end + 1) {
        const char *stop = memchr(text.ptr + i, '\n', text.len - i);
        end = stop ? (size_t)(stop - text.ptr) : text.len;
        StrView line = sv_make(text.ptr + i, (uint32_t)(end - i));
        const char *plain = plain_line(g, line), *out = NULL;
        const size_t n = strlen(plain);
        uint32_t row;
        if (!strncmp(plain, "/*", 2)) comment = true;
        if (!comment && strncmp(plain, "//", 2)) {
            if (plain[0] == '}' && path.count) in = path.items[--path.count];
            if (sdk_map_get(&t->lines, sv_from_cstr(line_key(g, in, plain)), &row))
                out = retyped(g, keep(g, line), t->types[row], true);
            if (n && plain[n - 1] == '{') {
                path.items = grow(path.items, &path.cap, path.count + 1, sizeof(*path.items));
                path.items[path.count++] = (char *)(uintptr_t)in;
                in = append(g, in, ".", opened_type(g, plain));
            }
        }
        if (strstr(plain, "*/")) comment = false;
        t->uses += out != NULL;
        fwrite(out ? out : line.ptr, 1, out ? strlen(out) : line.len, f);
        if (stop) fputc('\n', f);
    }
    free(path.items);
}

/* Writes the new types into the interface too. `changed` declarations must be found there. */
static bool replace_floats(Job *job, Graph *g, Retype *t, uint32_t changed) {
    char *path = join(job->x->out, "/", job->module, ".clang.swift"), *tmp = join(path, ".floats", "", "");
    SdkTsv in;
    bool opened = sdk_tsv_open(&in, path), ok = opened || fail(job, "%s: cannot read", path);
    FILE *f = ok ? fopen(tmp, "w") : NULL;
    if (ok && !f) ok = fail(job, "%s: %s", tmp, strerror(errno));
    if (f) {
        write_floats(g, sv_make(in.text, (uint32_t)in.size), t, f);
        ok = !ferror(f);
        ok = (fclose(f) == 0 && ok && rename(tmp, path) == 0) || fail(job, "%s: %s", path, strerror(errno));
        ok = ok && (t->uses == changed || fail(job, "%u declarations with CGFloat, %u in the interface", changed, t->uses));
    }
    if (opened) sdk_tsv_close(&in);
    free(path);
    free(tmp);
    return ok;
}

/* Gives the rows their new declarations and keeps the types of those that change. */
static bool set_floats(Job *job, Graph *g, Retype *t, uint32_t *changed) {
    for (uint32_t i = 0; i < g->count; i++) {
        Row *r = &g->rows[i];
        if (!t->types[i]) continue;
        const char *decl = retyped(g, r->decl, t->types[i], false), *dot = last_dot(r->path);
        if (!decl) return fail(job, "%s: '%s' is not '%s'", r->path, r->decl, t->types[i]);
        if (!strcmp(decl, r->decl)) { t->types[i] = NULL; continue; }
        const char *in = dot ? keep(g, sv_make(r->path, (uint32_t)(dot - r->path))) : "";
        sdk_map_put(&t->lines, sv_from_cstr(line_key(g, in, plain_line(g, sv_from_cstr(r->decl)))), i);
        r->decl = decl;
        ++*changed;
    }
    return true;
}

static bool find_floats(Job *job, Graph *g) {
    if (!sdk_map_get(&g->by_usr, sv_from_cstr(CGFLOAT_USR), NULL)) return true;
    uint32_t *asked = calloc((size_t)g->count + 1, sizeof(*asked)), n = 0, changed = 0;
    Retype t = { .types = calloc((size_t)g->count + 1, sizeof(*t.types)) };
    if (!asked || !t.types) { fprintf(stderr, "sdk extract: out of memory\n"); exit(2); }
    char *client = join(job->work, "/floats.swift", "", ""), *load = join(job->work, "/load.swift", "", "");
    FILE *f = open_client(job, load, "CoreGraphics");
    f = f && fclose(f) == 0 ? open_client(job, client, job->module) : NULL;
    for (uint32_t i = 0; f && i < g->count; i++) {
        if (!asks_float(&g->rows[i])) continue;
        write_value(f, g, &g->rows[i], "Q", i, "Never");
        asked[n++] = i;
    }
    bool ok = f && (fclose(f) == 0 || fail(job, "%s: %s", client, strerror(errno)));
    int pid;
    f = ok ? ask_compiler(job, client, load, "5", &pid) : NULL;
    ok = f != NULL;
    if (f) {
        read_floats(f, g, client, asked, n, t.types);
        sdk_run_end(f, pid);
        ok = set_floats(job, g, &t, &changed) && (!changed || (ask_inits(job, g, client, load, t.types) &&
                                                               replace_floats(job, g, &t, changed)));
        fprintf(stderr, "%s: %u of %u declarations with Double have CGFloat\n", job->module, changed, n);
    }
    sdk_map_free(&t.lines);
    free(t.types);
    free(asked);
    free(client);
    free(load);
    return ok;
}

/* ---- Output ---- */

static int by_columns(const void *a, const void *b) {
    const Row *x = a, *y = b;
    int c = strcmp(x->path, y->path);
    if (!c) c = strcmp(x->kind, y->kind);
    if (!c) c = (int)x->is_static - (int)y->is_static;
    if (!c) c = strcmp(x->usr, y->usr);
    if (!c) c = strcmp(x->decl, y->decl);
    if (!c) c = strcmp(x->mangled, y->mangled);
    if (!c) c = strcmp(x->conformances, y->conformances);
    if (!c) c = strcmp(x->generics, y->generics);
    return c ? c : strcmp(x->available, y->available);
}

static int by_word(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Relations come in the order of a hash table: sorts the words, and drops repeated ones. */
static const char *sort_words(Graph *g, const char *list) {
    char *s = arena_copy_cstr(&g->arena, list);
    const char **words = NULL;
    uint32_t n = 0, cap = 0;
    for (char *w = strtok(s, " "); w; w = strtok(NULL, " ")) {
        words = grow(words, &cap, n + 1, sizeof(*words));
        words[n++] = w;
    }
    if (n > 1) qsort(words, n, sizeof(*words), by_word);
    g->text.len = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (i && !strcmp(words[i], words[i - 1])) continue;
        if (i) text_add(&g->text, " ", 1);
        text_add(&g->text, words[i], strlen(words[i]));
    }
    free(words);
    return n ? arena_copy_bytes(&g->arena, g->text.data, g->text.len) : "";
}

static void sort_relations(Graph *g, Row *r) {
    r->conformances = sort_words(g, r->conformances);
    r->inherits = sort_words(g, r->inherits);
    if (r->superclass[0]) r->inherits = append(g, append(g, "", "", r->superclass), r->inherits[0] ? " " : "", r->inherits);
}

static bool write_rows(Job *job, Graph *g) {
    static const char *const origins[] = { "clang", "import", "swift" };
    for (uint32_t i = 0; i < g->count; i++) sort_relations(g, &g->rows[i]);
    if (g->count) qsort(g->rows, g->count, sizeof(*g->rows), by_columns);
    char *tmp = join(job->work, "/rows", "", "");
    char *path = join(job->x->out, "/", job->module, ".clang.tsv");
    FILE *f = fopen(tmp, "w");
    bool ok = f || fail(job, "%s: %s", tmp, strerror(errno));
    if (f) {
        fputs("#path\tkind\tstatic\tusr\tdeclaration\tmangled\torigin\tconformances\tgenerics\t"
              "module\tavailable\tinherits\tmode6\n", f);
        for (uint32_t i = 0; i < g->count; i++) {
            const Row *r = &g->rows[i];
            if (i && by_columns(r, r - 1) == 0) continue;
            sdk_tsv_write(f, r->path, false);
            sdk_tsv_write(f, r->kind, false);
            sdk_tsv_write(f, r->is_static ? "1" : "0", false);
            sdk_tsv_write(f, r->usr, false);
            sdk_tsv_write(f, r->decl, false);
            sdk_tsv_write(f, r->mangled, false);
            sdk_tsv_write(f, origins[r->origin], false);
            sdk_tsv_write(f, r->conformances, false);
            sdk_tsv_write(f, r->generics, false);
            sdk_tsv_write(f, g->roots[r->root], false);
            sdk_tsv_write(f, r->available, false);
            sdk_tsv_write(f, r->inherits, false);
            sdk_tsv_write(f, r->mode6 ? r->mode6 : "", true);
        }
        ok = !ferror(f);
        if (fclose(f) != 0 || !ok) ok = fail(job, "%s: %s", tmp, strerror(errno));
    }
    if (ok && rename(tmp, path) != 0) ok = fail(job, "%s: %s", path, strerror(errno));
    free(tmp);
    free(path);
    return ok;
}

/* ---- Explicit submodules ----
 * `import M` leaves them out, and so do both tools: C functions such as `free` are only in one. The
 * module maps name them. */

static bool is_map_word(char c) { return c && !strchr(" \t\r\n{}[]*,\"!", c); }

/* The next word, mark or string (with its quotes) of a module map; empty at the end. */
static StrView map_token(StrView s, uint32_t *at) {
    uint32_t i = *at;
    for (;;) {
        while (i < s.len && strchr(" \t\r\n", s.ptr[i])) i++;
        if (i + 1 >= s.len || s.ptr[i] != '/' || (s.ptr[i + 1] != '/' && s.ptr[i + 1] != '*')) break;
        const bool line = s.ptr[i + 1] == '/';
        for (i += 2; i < s.len; i++)
            if (line ? s.ptr[i] == '\n' : s.ptr[i] == '/' && s.ptr[i - 1] == '*') { i++; break; }
    }
    uint32_t start = i;
    if (i < s.len && s.ptr[i] == '"') {
        for (i++; i < s.len && s.ptr[i] != '"'; i++) continue;
        if (i < s.len) i++;
    } else if (i < s.len && !is_map_word(s.ptr[i])) i++;
    else while (i < s.len && is_map_word(s.ptr[i])) i++;
    *at = i;
    return sv_make(s.ptr + start, i - start);
}

typedef struct MapLevel { size_t path; bool explicit; } MapLevel;

static void add_submodule(const Job *job, const Text *path, Names *out) {
    size_t n = strlen(job->module);
    if (path->len <= n || memcmp(path->data, job->module, n) != 0 || path->data[n] != '.') return;
    for (uint32_t i = 0; i < out->count; i++)
        if (!strcmp(out->items[i], path->data)) return;
    out->items = grow(out->items, &out->cap, out->count + 1, sizeof(*out->items));
    out->items[out->count++] = join(path->data, "", "", "");
}

/* What is inside an explicit submodule is left out as well. */
static void scan_map(const Job *job, StrView s, Names *out) {
    Text path = { 0 };
    MapLevel *levels = NULL;
    uint32_t depth = 0, cap = 0, at = 0;
    bool explicit = false;
    StrView name = sv_empty();
    text_add(&path, "", 0);
    for (StrView w; (w = map_token(s, &at)).len;) {
        if (sv_eq_cstr(w, "explicit")) explicit = true;
        else if (sv_eq_cstr(w, "module")) name = map_token(s, &at);
        else if (w.ptr[0] == '"') name = sv_empty();         /* `extern module M "file"` */
        else if (sv_eq_cstr(w, "{")) {
            const bool named = name.len && !sv_eq_cstr(name, "*");
            levels = grow(levels, &cap, depth + 1, sizeof(*levels));
            levels[depth] = (MapLevel){ path.len, explicit || (depth && levels[depth - 1].explicit) };
            if (named) {
                if (name.ptr[0] == '"') name = sv_make(name.ptr + 1, name.len - 2);
                if (path.len) text_add(&path, ".", 1);
                text_add(&path, name.ptr, name.len);
                if (levels[depth].explicit) add_submodule(job, &path, out);
            }
            depth++;
            explicit = false;
            name = sv_empty();
        } else if (sv_eq_cstr(w, "}") && depth) {
            path.len = levels[--depth].path;
            path.data[path.len] = 0;
        }
    }
    free(levels);
    free(path.data);
}

static bool scan_map_file(const Job *job, char *path, Names *out) {
    SdkTsv t;
    bool ok = sdk_tsv_open(&t, path);
    if (ok) {
        scan_map(job, sv_make(t.text, (uint32_t)t.size), out);
        sdk_tsv_close(&t);
    }
    free(path);
    return ok;
}

/* The maps of usr/include and of the directories in it. */
static void scan_includes(const Job *job, Names *out) {
    char *dir = join(job->x->sdk, "/usr/include", "", "");
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        if (strstr(e->d_name, ".modulemap")) scan_map_file(job, join(dir, "/", e->d_name, ""), out);
        else if (e->d_type == DT_DIR) {
            char *sub = join(dir, "/", e->d_name, "/module.modulemap");
            scan_map_file(job, sub, out);
        }
    }
    if (d) closedir(d);
    free(dir);
}

static void find_explicit(const Job *job, Names *out) {
    static const char *const places[] = { "/System/Library/Frameworks/", "/System/Library/SubFrameworks/" };
    for (int i = 0; i < 2; i++) {
        char *framework = join(job->x->sdk, places[i], job->module, ".framework/Modules/module.modulemap");
        if (scan_map_file(job, framework, out)) return;
    }
    scan_includes(job, out);
    scan_map_file(job, join(job->x->toolchain_bin, "/../lib/swift/clang/include/module.modulemap", "", ""), out);
}

/* ---- The module that the tools do not show ----
 * Both print nothing for a module with the name SwiftShims, though a program can import it. A module with
 * another name and the same headers gives the same declarations with the same identities. */

#define UNSHOWN "SwiftShims"
#define COPY UNSHOWN "Copy"

static bool write_copy_map(Job *job) {
    char *dir = join(job->x->sdk, "/usr/lib/swift/shims", "", ""), *from = join(dir, "/module.modulemap", "", "");
    char *to = join(job->work, "/module.modulemap", "", "");
    SdkTsv t;
    const bool open = sdk_tsv_open(&t, from);
    FILE *f = open ? fopen(to, "w") : NULL;
    bool ok = f || fail(job, "%s: %s", open ? to : from, strerror(errno));
    if (f) {
        StrView s = sv_make(t.text, (uint32_t)t.size);
        uint32_t at = 0;
        bool inside = false;
        fputs("module " COPY " [system] {\n  export *\n", f);
        for (StrView w; (w = map_token(s, &at)).len;) {
            if (sv_eq_cstr(w, "module")) inside = sv_eq_cstr(map_token(s, &at), UNSHOWN);
            else if (inside && sv_eq_cstr(w, "header") && (w = map_token(s, &at)).len > 2)
                fprintf(f, "  header \"%s/%.*s\n", dir, (int)w.len - 1, w.ptr + 1);
        }
        fputs("}\n", f);
        ok = fclose(f) == 0 || fail(job, "%s: %s", to, strerror(errno));
    }
    if (open) sdk_tsv_close(&t);
    free(dir);
    free(from);
    free(to);
    return ok;
}

/* Copies what a tool wrote about the copy, with the name of the module. */
static bool rename_copy(Job *job, const char *from, const char *to) {
    SdkTsv t;
    if (!sdk_tsv_open(&t, from)) return fail(job, "%s: %s", from, strerror(errno));
    FILE *f = fopen(to, "w");
    if (f) {
        const size_t n = sizeof(COPY) - 1;
        for (size_t i = 0; i < t.size;) {
            const bool here = t.text[i] == COPY[0] && t.size - i >= n && !memcmp(t.text + i, COPY, n);
            if (here) fputs(UNSHOWN, f);
            else fputc(t.text[i], f);
            i += here ? n : 1;
        }
    }
    sdk_tsv_close(&t);
    return (f && fclose(f) == 0) || fail(job, "%s: %s", to, strerror(errno));
}

/* ---- Tools ---- */

/* `#define ELEMENT NSAccessibilityElement`, where the name is that of a class and of a protocol. The importer tries
 * the macro and leaves it out, and a compile says nothing. The tools that print a module print all of it as well,
 * but give this error, which has no place in a source, and end with status 1. */
static bool is_macro_error(const char *line) {
    static const char start[] = "<unknown>:0: error: reference to '", end[] = "' is ambiguous\n";
    const size_t n = strlen(line);
    return n > sizeof(start) + sizeof(end) && !strncmp(line, start, sizeof(start) - 1) &&
           !strcmp(line + n - (sizeof(end) - 1), end);
}

/* Runs a tool that writes `out`. */
/* A forward declaration fixes the ABI of an enum, but the importer can
 * omit methods mentioning it until its cases are visible. Facts are sorted
 * by USR. A case of c:@E@Name has a USR beginning with c:@E@Name@. */
static void enum_cases(Graph *g, const char *path, Names *forward, SdkMap *defined) {
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) return;
    StrView f[64];
    while (sdk_tsv_row(&t, &g->arena, f, 64) >= 2) {
        if (f[0].len <= 5) continue;
        const int order = memcmp(f[0].ptr, "c:@E@", 5);
        if (order > 0) break;
        if (order < 0) continue;
        const char *at = memchr(f[0].ptr + 5, '@', f[0].len - 5);
        if (at) {
            StrView key = sv_make(f[0].ptr, (uint32_t)(at - f[0].ptr));
            if (!sdk_map_get(defined, key, NULL)) sdk_map_put(defined, arena_copy_sv(&g->arena, key), 1);
        } else if (forward) {
            forward->items = grow(forward->items, &forward->cap, forward->count + 1, sizeof(*forward->items));
            forward->items[forward->count++] = arena_copy_bytes(&g->arena, f[0].ptr, f[0].len);
        }
    }
    sdk_tsv_close(&t);
}

/* Load only unambiguous definitions from public framework headers. Keep
 * the same imports for the interface and both versions of the graph. */
static bool complete_enums(Job *job, Graph *g) {
    Names refs = {0};
    SdkMap local = {0};
    char *own = join(job->x->out, "/", job->module, ".facts.tsv");
    enum_cases(g, own, &refs, &local);
    free(own);
    uint32_t n = 0;
    for (uint32_t i = 0; i < refs.count; i++)
        if (!sdk_map_get(&local, sv_from_cstr(refs.items[i]), NULL)) refs.items[n++] = refs.items[i];
    sdk_map_free(&local);
    if (!n) { free(refs.items); return true; }
    const char **owners = ARENA_ALLOC_N(&g->arena, const char *, n);
    memset(owners, 0, n * sizeof(*owners));
    DIR *dir = opendir(job->x->out);
    if (!dir) { free(refs.items); return fail(job, "%s: %s", job->x->out, strerror(errno)); }
    for (struct dirent *e; (e = readdir(dir));) {
        const char *file = e->d_name;
        size_t len = strspn(file, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
        if (!len || strcmp(file + len, ".facts.tsv")) continue;
        const char *m = arena_copy_bytes(&g->arena, file, len);
        char *base = join(job->x->sdk, "/System/Library/Frameworks/", m, ".framework/Headers/");
        char *header = join(base, m, ".h", "");
        free(base);
        bool exists = access(header, R_OK) == 0;
        free(header);
        if (!exists) continue;
        SdkMap cases = {0};
        char *path = join(job->x->out, "/", file, "");
        enum_cases(g, path, NULL, &cases);
        free(path);
        for (uint32_t i = 0; i < n; i++)
            if (sdk_map_get(&cases, sv_from_cstr(refs.items[i]), NULL)) owners[i] = owners[i] ? "" : m;
        sdk_map_free(&cases);
    }
    closedir(dir);
    free(refs.items);
    FILE *out = NULL;
    SdkMap seen = {0};
    for (uint32_t i = 0; i < n; i++) {
        const char *m = owners[i];
        if (!m || !*m || sdk_map_get(&seen, sv_from_cstr(m), NULL)) continue;
        if (!out) {
            job->preinclude = join(job->work, "/definitions.h", "", "");
            out = fopen(job->preinclude, "w");
            if (!out) return fail(job, "%s: %s", job->preinclude, strerror(errno));
        }
        sdk_map_put(&seen, sv_from_cstr(m), 1);
        fprintf(out, "#include <%s/%s.h>\n", m, m);
    }
    sdk_map_free(&seen);
    return !out || fclose(out) == 0 || fail(job, "%s: %s", job->preinclude, strerror(errno));
}

static bool run(Job *job, char *const argv[], const char *out) {
    char shell[] = "/bin/sh", flag[] = "-c", both[] = "exec \"$0\" \"$@\" 2>&1";
    char *all[40] = { shell, flag, both };
    size_t n = 0;
    for (; argv[n]; n++) {
        if (n + 8 >= sizeof(all) / sizeof(all[0])) return fail(job, "%s: too many arguments", argv[0]);
        all[n + 3] = argv[n];
    }
    if (job->preinclude) {
        all[n + 3] = "-Xcc";
        all[n + 4] = "-include";
        all[n + 5] = "-Xcc";
        all[n + 6] = job->preinclude;
    }
    int pid, status = 0;
    FILE *f = sdk_run_about(job->x, job->module, all, &pid);
    if (!f) return fail(job, "%s: %s", argv[0], strerror(errno));
    uint32_t macros = 0, others = 0;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        const bool macro = is_macro_error(line);
        macros += macro;
        others += !macro && strstr(line, "error: ") != NULL;
        fprintf(stderr, "%s%s", macro ? "a macro is left out: " : "", line);
    }
    free(line);
    fclose(f);
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return fail(job, "%s: %s", argv[0], strerror(errno));
    const bool only_macros = WIFEXITED(status) && WEXITSTATUS(status) == 1 && macros && !others;
    if (status != 0 && !only_macros) return fail(job, "%s failed", argv[0]);
    return !only_macros || access(out, F_OK) == 0 || fail(job, "%s wrote nothing", argv[0]);
}

static bool make_interface(Job *job, Graph *g) {
    const SdkExtract *x = job->x;
    char *tool = join(x->toolchain_bin, "/swift-synthesize-interface", "", "");
    char *tmp = join(job->work, "/interface", "", ""), *raw = join(job->work, "/raw", "", "");
    char *path = join(x->out, "/", job->module, ".clang.swift");
    const bool copy = !strcmp(job->module, UNSHOWN);
    char *argv[] = { tool, "-module-name", (char *)(uintptr_t)(copy ? COPY : job->module), "-include-submodules",
        "-print-fully-qualified-types", "-target", (char *)(uintptr_t)x->target, "-sdk",
        (char *)(uintptr_t)x->sdk, "-module-cache-path", (char *)(uintptr_t)x->cache, "-o", copy ? raw : tmp,
        copy ? "-I" : NULL, job->work, NULL };
    bool ok = (!copy || write_copy_map(job)) && run(job, argv, copy ? raw : tmp) && (!copy || rename_copy(job, raw, tmp)) &&
              replace_hidden(job, g, tmp);
    if (ok && rename(tmp, path) != 0) ok = fail(job, "%s: %s", path, strerror(errno));
    free(tool);
    free(tmp);
    free(raw);
    free(path);
    return ok;
}

static bool make_graph(Job *job, const char *module) {
    const SdkExtract *x = job->x;
    char *tool = join(x->toolchain_bin, "/swift-symbolgraph-extract", "", "");
    const bool copy = !strcmp(module, UNSHOWN);
    char *argv[] = { tool, "-module-name", (char *)(uintptr_t)(copy ? COPY : module), "-target",
        (char *)(uintptr_t)x->target, "-sdk", (char *)(uintptr_t)x->sdk, "-module-cache-path",
        (char *)(uintptr_t)x->cache, "-output-dir", job->work, "-minimum-access-level", "private",
        "-include-spi-symbols", "-skip-inherited-docs", "-skip-synthesized-members", "-swift-version",
        (char *)(uintptr_t)job->mode,
        copy ? "-I" : NULL, job->work, NULL };
    char *made = join(job->work, "/", copy ? COPY : module, ".symbols.json");
    bool ok = run(job, argv, made);
    free(made);
    if (ok && copy) {
        char *from = join(job->work, "/" COPY ".symbols.json", "", "");
        char *to = join(job->work, "/" UNSHOWN ".symbols.json", "", "");
        ok = rename_copy(job, from, to) && (unlink(from) == 0 || fail(job, "%s: %s", from, strerror(errno)));
        free(from);
        free(to);
    }
    free(tool);
    return ok;
}

static void remove_work(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *path = join(dir, "/", e->d_name, "");
        unlink(path);
        free(path);
    }
    closedir(d);
    rmdir(dir);
}

static void free_graph(Graph *g) {
    sdk_map_free(&g->by_usr);
    sdk_map_free(&g->hidden_names);
    free(g->hidden);
    free(g->rows);
    free(g->roots);
    for (uint32_t i = 0; i < g->explicit.count; i++) free(g->explicit.items[i]);
    free(g->explicit.items);
    free(g->text.data);
    arena_free(&g->arena);
}

/* ---- Names in Swift 6 mode ----
 * Notes beside a header can give a declaration one name in Swift 5 mode and another one later: `NWPath` is `__NWPath`
 * then. The symbol graph of mode 6 has the names of that mode, but none that starts with `__`. About a declaration
 * that it does not have under the same name the compiler is asked in both modes: is there one with the same name, and
 * is there one with `__`, or without if the name has it? */

typedef struct ModeAsk {
    uint32_t row;
    const char *parent, *parent6;     /* paths of the type around it; NULL at top level */
    const char *name, *other;
    bool none[2][2];                  /* per mode: no `name`, no `other` */
} ModeAsk;

typedef struct Modes {
    ModeAsk *items;
    uint32_t count, cap;
    SdkMap types;                     /* path of a type with another name: index of its row */
} Modes;

static const char *own_name(const Row *r) {
    const char *dot = last_dot(r->path);
    return dot ? dot + 1 : r->path;
}

/* The path of a type in mode 6; NULL when a name in it is not known. */
static const char *path_in_6(const Graph *g, const Modes *m, Graph *to, StrView path) {
    const char *out = "";
    for (uint32_t start = 0; start < path.len;) {
        uint32_t end = start, i;
        while (end < path.len && path.ptr[end] != '.') end++;
        const char *name = keep(to, sv_make(path.ptr + start, end - start));
        if (sdk_map_get(&m->types, sv_make(path.ptr, end), &i)) name = g->rows[i].mode6;
        if (!strcmp(name, "?")) return NULL;
        out = append(to, out, start ? "." : "", name);
        start = end + 1;
    }
    return out;
}

static void add_ask(const Graph *g, Graph *to, Modes *m, uint32_t row) {
    const Row *r = &g->rows[row];
    const char *dot = last_dot(r->path), *name = own_name(r);
    const bool init = !strncmp(name, "init(", 5) && name[5] != ')';
    ModeAsk a = { .row = row, .name = name };
    if (dot) {
        const StrView parent = sv_make(r->path, (uint32_t)(dot - r->path));
        a.parent = keep(to, parent);
        if (!(a.parent6 = path_in_6(g, m, to, parent))) return;     /* who cannot name the type needs no member of it */
    }
    if (init) a.other = !strncmp(name + 5, "__", 2) ? append(to, "init(", "", name + 7) : append(to, "init(", "__", name + 5);
    else a.other = !strncmp(name, "__", 2) ? name + 2 : append(to, "__", "", name);
    m->items = grow(m->items, &m->cap, m->count + 1, sizeof(*m->items));
    m->items[m->count++] = a;
}

static void write_mode_ask(FILE *f, const Row *r, const char *parent, const char *name) {
    const bool type = is_type_kind(r->kind) || !strcmp(r->kind, "typealias");
    const bool instance = parent && !type && !r->is_static && strcmp(r->kind, "init") && strcmp(r->kind, "case");
    fputs("@MainActor func q(", f);
    if (type || instance) {
        fputs("_ x: ", f);
        if (parent) write_path(f, parent);
        if (parent && type) fputc('.', f);
        if (type) write_path(f, name);
    }
    fputs(") { ", f);
    if (!type) {
        fputs("_ = ", f);
        if (parent && instance) fputc('x', f); else if (parent) write_path(f, parent);
        if (parent) fputc('.', f);
        write_path(f, name);
    }
    fputs(" }\n", f);
}

static bool says_none(const char *message) {
    return strstr(message, "cannot find ") || strstr(message, "has no member") || strstr(message, "is not a member type");
}

/* Two lines for each question: the same name, then the other one. */
static bool ask_in_mode(Job *job, const Graph *g, Modes *m, uint32_t from, bool six) {
    char *client = join(job->work, six ? "/mode6.swift" : "/mode5.swift", "", ""), *line = NULL;
    FILE *f = fopen(client, "w");
    bool ok = f || fail(job, "%s: %s", client, strerror(errno));
    size_t cap = 0, n = strlen(client);
    int pid;
    if (f) {
        write_imports(f, job, g);
        for (uint32_t i = from; i < m->count; i++) {
            const ModeAsk *a = &m->items[i];
            const char *parent = six ? a->parent6 : a->parent;
            write_mode_ask(f, &g->rows[a->row], parent, a->name);
            write_mode_ask(f, &g->rows[a->row], parent, a->other);
        }
        ok = fclose(f) == 0 || fail(job, "%s: %s", client, strerror(errno));
    }
    f = ok ? ask_compiler(job, client, NULL, six ? "6" : "5", &pid) : NULL;
    while (f && getline(&line, &cap, f) > 0) {
        const char *message = strstr(line, ": error: ");
        if (!message || strncmp(line, client, n) != 0 || line[n] != ':' || !says_none(message)) continue;
        const unsigned long at = strtoul(line + n + 1, NULL, 10), first = g->explicit.count + 2;
        if (at < first || (at - first) / 2 >= m->count - from) continue;
        m->items[from + (at - first) / 2].none[six][(at - first) % 2] = true;
    }
    if (f) sdk_run_end(f, pid);
    free(line);
    free(client);
    return ok && f;
}

/* The compiler answers the same in both modes: the same name. */
static void set_mode_name(Graph *g, const Graph *six, Modes *m, const ModeAsk *a) {
    Row *r = &g->rows[a->row];
    uint32_t i;
    if (a->none[0][0] == a->none[1][0] && a->none[0][1] == a->none[1][1]) return;
    if (a->none[0][1] && !a->none[1][1]) r->mode6 = a->other;
    else if (a->none[0][0] || !a->none[1][0]) return;
    else r->mode6 = sdk_map_get(&six->by_usr, sv_from_cstr(r->usr), &i) ? keep(g, sv_from_cstr(own_name(&six->rows[i]))) : "?";
    if (is_type_kind(r->kind)) sdk_map_put(&m->types, sv_from_cstr(r->path), a->row);
}

static uint32_t depth_of(const Row *r) {
    uint32_t n = 0;
    for (const char *p = r->path; *p && *p != '('; p++) n += *p == '.';
    return n;
}

/* The key of a declaration in the graph: its usr and its own name, since an async twin has the same usr. */
static StrView mode_key(Graph *g, const Row *r) { return sv_from_cstr(append(g, r->usr, "\t", own_name(r))); }

/* Types come before what they contain. */
static bool ask_modes(Job *job, Graph *g, Graph *six) {
    SdkMap known = { 0 };
    Modes m = { 0 };
    uint32_t deepest = 0, changed = 0;
    bool ok = true;
    for (uint32_t i = 0; i < six->count; i++) sdk_map_put(&known, mode_key(six, &six->rows[i]), i);
    for (uint32_t i = 0; i < g->count; i++) if (depth_of(&g->rows[i]) > deepest) deepest = depth_of(&g->rows[i]);
    for (uint32_t depth = 0; ok && depth <= deepest; depth++) {
        const uint32_t from = m.count;
        for (uint32_t i = 0; i < g->count; i++) {
            const Row *r = &g->rows[i];
            if (r->origin == FROM_CLANG && depth_of(r) == depth && !sdk_map_get(&known, mode_key(six, r), NULL))
                add_ask(g, six, &m, i);
        }
        if (m.count == from) continue;
        ok = ask_in_mode(job, g, &m, from, false) && ask_in_mode(job, g, &m, from, true);
        for (uint32_t i = from; ok && i < m.count; i++) set_mode_name(g, six, &m, &m.items[i]);
    }
    for (uint32_t i = 0; i < g->count; i++) if (g->rows[i].mode6) g->rows[i].mode6 = keep(g, sv_from_cstr(g->rows[i].mode6));
    for (uint32_t i = 0; i < g->count; i++) changed += g->rows[i].mode6 != NULL;
    if (changed) fprintf(stderr, "%s: %u declarations have another name in Swift 6 mode\n", job->module, changed);
    sdk_map_free(&known);
    sdk_map_free(&m.types);
    free(m.items);
    return ok;
}

static bool find_modes(Job *job, Graph *g) {
    Job in_6 = *job;
    Graph six = { 0 };
    in_6.mode = "6";
    in_6.work = join(job->x->out, "/.clang6.", job->module, ".XXXXXX");
    if (!mkdtemp(in_6.work)) {
        fail(job, "%s: %s", in_6.work, strerror(errno));
        free(in_6.work);
        return false;
    }
    arena_init(&six.arena, 1u << 20);
    bool ok = (strcmp(job->module, UNSHOWN) || write_copy_map(&in_6)) && make_graph(&in_6, job->module);
    for (uint32_t i = 0; ok && i < g->explicit.count; i++) if (!make_graph(&in_6, g->explicit.items[i])) job->err[0] = 0;
    ok = ok && read_graphs(&in_6, &six) && ask_modes(&in_6, g, &six);
    remove_work(in_6.work);
    free_graph(&six);
    free(in_6.work);
    return ok;
}

bool sdk_extract_clang(const SdkExtract *x, const char *module, char *err, size_t cap) {
    Job job = { .x = x, .module = module, .err = err, .err_cap = cap, .mode = "5" };
    job.work = join(x->out, "/.clang.", module, ".XXXXXX");
    if (!mkdtemp(job.work)) {
        fail(&job, "%s: %s", job.work, strerror(errno));
        free(job.work);
        return false;
    }
    Graph g = { 0 };
    arena_init(&g.arena, 1u << 20);
    bool ok = complete_enums(&job, &g) && make_interface(&job, &g) && make_graph(&job, module);
    if (ok) find_explicit(&job, &g.explicit);
    for (uint32_t i = 0; ok && i < g.explicit.count; i++)
        if (!make_graph(&job, g.explicit.items[i])) {        /* it may need another platform */
            fprintf(stderr, "%s: no symbol graph\n", g.explicit.items[i]);
            err[0] = 0;
        }
    ok = ok && read_graphs(&job, &g) && find_unseen(&job, &g);
    if (ok) {
        find_origins(&g);
        ok = find_floats(&job, &g) && find_mangled(&job, &g) && find_modes(&job, &g) && write_rows(&job, &g);
    }
    remove_work(job.work);
    free(job.preinclude);
    free_graph(&g);
    free(job.work);
    return ok;
}
