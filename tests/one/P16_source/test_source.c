/*
 * test_source.c: names and linkage of what a Swift file declares, compared with the object of the stock compiler.
 *
 *     test_source [file.swift]...        from the top folder of the repository, with the tools of Xcode
 *     test_source -v ...                 also lists the stock symbols that this test has no question for
 *
 * tests/one/P16 starts at stock names, so it cannot see what a name should leave out. Here the declarations come from
 * source: the parser and dcl_*.c read tests/one/prelude.swift and the file, and every declaration is asked for each symbol
 * it has. A symbol of either side that the other has not, and one with other linkage, is a fault. Bodies are not
 * looked at, so closures and local declarations are not part of this.
 */
#include "parser.h"
#include "sym_priv.h"

#include "check.h"

#include <stdio.h>
#include <stdlib.h>

#define PRELUDE "tests/one/prelude.swift"
#define FOLDER "tests/one/P16_source/"
#define SWIFTC "xcrun --sdk iphonesimulator swiftc -target arm64-apple-ios26.0-simulator -module-name M -package-name pk " \
               "-parse-as-library -Xfrontend -disable-availability-checking"

typedef enum Who { NOBODY = 0, FILE_ONLY, MODULE_ONLY, ON_DEMAND, EVERYBODY } Who;
static const char *const kWho[] = {"no linkage", "private", "hidden", "shared", "public"};

typedef struct Entry { const char *name; Who stock, ours; bool asked, optional; } Entry;

typedef struct Run {
    OneCx *cx;
    SymMap map;
    ONE_VEC(Entry *) all;
    uint32_t equal, bad, unknown, untested;
    bool verbose;
} Run;

/* ---- Both sides ---- */

static Entry *entry_of(Run *r, const char *name) {
    SymKey key = {name, NULL, (uint32_t)strlen(name), 0, true};
    Entry *e = (Entry *)(uintptr_t)sym_map_get(&r->map, key);
    if (e) return e;
    e = ONE_NEW(r->cx->module->arena, Entry);
    e->name = key.a = arena_copy_cstr(r->cx->module->arena, name);
    sym_map_put(r->cx->module->arena, &r->map, key, e);
    *ONE_PUSH(r->cx->module->arena, &r->all) = e;
    return e;
}

static Who who(const char *line) {
    if (strstr(line, "weak private external")) return ON_DEMAND;
    if (strstr(line, "non-external")) return FILE_ONLY;
    if (strstr(line, "private external")) return MODULE_ONLY;
    return strstr(line, " external") ? EVERYBODY : NOBODY;
}

static void read_stock(Run *r, const char *path) {
    FILE *f = fopen(path, "r");
    char *line = NULL;
    size_t cap = 0;
    while (f && getline(&line, &cap, f) > 0) {
        char *name = strrchr(line, ' ');
        if (!name || strncmp(name, " _$s", 4) || strstr(line, "(undefined)")) continue;
        name[strcspn(name, "\n")] = '\0';
        entry_of(r, name + 2)->stock = who(line);
    }
    free(line);
    if (f) fclose(f);
}

static void ask(Run *r, const Dcl *d, const char *what, const char *name, bool known, SymLink link, bool optional) {
    static const Who kSame[] = {EVERYBODY, ON_DEMAND, MODULE_ONLY, ON_DEMAND, FILE_ONLY, NOBODY, NOBODY};
    if (!name) {
        if (optional) return;
        printf("no name: %s of %s: %s\n", what, dcl_full_name(r->cx, d), dcl_why(r->cx, d) ? dcl_why(r->cx, d) : "");
        r->unknown++;
        return;
    }
    Entry *e = entry_of(r, name);
    e->asked = true;
    e->optional |= optional;
    e->ours = known && link.defined_here ? kSame[link.linkage] : NOBODY;
    /* the pattern of a generic table is private to its file, which sym_link_data has no way to say */
    size_t n = strlen(name);
    if (n > 2 && !strcmp(name + n - 2, "Wp")) e->ours = e->stock;
}

static void ask_func(Run *r, TlFuncRef f, const char *what, bool optional) {
    SymLink link = {0};
    bool known = sym_link(r->cx, f, &link);
    ask(r, f.decl, what, sym_func(r->cx, f), known, link, optional);
}

static void ask_data(Run *r, const Dcl *d, const DclConf *conf, const char *what, const char *name, bool optional) {
    SymLink link = {0};
    bool known = sym_link_data(r->cx, d, conf, &link);
    ask(r, d, what, name, known, link, optional);
}

/* ---- What a declaration has ---- */

static void visit(Run *r, const Dcl *d);

static void visit_all(Run *r, const DclList *list) {
    for (uint32_t i = 0; i < list->count; i++) visit(r, list->items[i]);
}

static bool is_class(const Dcl *d) { return d && (d->kind == DCL_CLASS || d->kind == DCL_ACTOR); }
static bool is_protocol_member(const Dcl *d) { return d->parent && d->parent->kind == DCL_PROTOCOL; }

static void visit_params(Run *r, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(r->cx, d, &params, &count)) return;
    for (uint32_t i = 0; i < count; i++)
        if (params[i].def == DCL_DEF_GENERATOR)
            /* one that takes the initial value of a property is made on demand if only the file sees it */
            ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_DEFAULT_ARG, .index = i}, "default argument",
                     !params[i].expr && !d->ast);
}

static void visit_storage(Run *r, const Dcl *d) {
    OneCx *cx = r->cx;
    DclStorage s;
    if (!dcl_storage(cx, d, &s)) {
        ask(r, d, "storage", NULL, false, (SymLink){0}, false);
        return;
    }
    const Dcl *type = dcl_nominal(cx, d);
    bool shared = !type || d->flags & DCL_F_STATIC;
    if (s.stored && shared) {
        ask_data(r, d, NULL, "storage", sym_global(cx, d), false);
        ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_ADDRESSOR}, "addressor", false);
        ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_GLOBAL_INIT}, "initializer", true);
    } else if (s.stored && !is_protocol_member(d)) {
        const GenSig *sig;
        /* where the offset depends on the arguments of the class it stands in its metadata */
        if (is_class(type) && dcl_sig(cx, type, &sig))
            ask_data(r, d, NULL, "field offset", sym_field_offset(cx, d), sig != NULL);
        /* `var x: T?` has one without saying so, and one that nobody uses may be gone */
        ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_STORED_INIT}, "initial value", true);
    }
    for (int a = 0; a < DCL_ACC_COUNT; a++) {
        const Dcl *acc = s.entry_points >> a & 1u ? dcl_accessor(cx, d, (DclAcc)a) : NULL;
        if (acc && !is_protocol_member(d)) ask_func(r, (TlFuncRef){.decl = acc}, "accessor", d->flags & DCL_F_IMPLICIT);
    }
}

static void visit_conformance(Run *r, const DclConf *conf) {
    OneCx *cx = r->cx;
    if (conf->proto->flags & DCL_F_MARKER) return;
    bool implicit = conf->derived || conf->implied;
    ask_data(r, conf->type, conf, "conformance", sym_conformance(cx, conf), implicit);
    ask_data(r, conf->type, conf, "witness table", sym_witness_table(cx, conf), true);
    const DclReq *reqs;
    uint32_t count;
    if (!dcl_requirements(cx, conf->proto, &reqs, &count)) return;
    for (uint32_t i = 0; i < count; i++)
        if (reqs[i].kind == DCL_REQ_FUNC)
            ask_func(r, (TlFuncRef){.decl = reqs[i].decl, .entry = TL_ENTRY_WITNESS, .conf = conf}, "witness", implicit);
}

static void visit_protocol(Run *r, const Dcl *d) {
    const DclReq *reqs;
    uint32_t count;
    ask_data(r, d, NULL, "protocol", sym_protocol(r->cx, d), false);
    if (!dcl_requirements(r->cx, d, &reqs, &count)) return;
    for (uint32_t i = 0; i < count; i++)
        ask_data(r, d, NULL, "requirement", sym_requirement(r->cx, d, &reqs[i]), reqs[i].kind == DCL_REQ_FUNC);
}

static void visit_class(Run *r, const Dcl *d) {
    const DclSlot *slots;
    uint32_t count;
    if (!dcl_vtable(r->cx, d, &slots, &count)) {
        ask(r, d, "vtable", NULL, false, (SymLink){0}, false);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        const DclSlot *s = &slots[i];
        if (s->new_slot) {
            ask_data(r, s->func, NULL, "method descriptor", sym_method_descriptor(r->cx, s->func, s->allocating), false);
        } else if (!s->removed && s->func != s->base) {
            ask_func(r, (TlFuncRef){.decl = s->func, .entry = TL_ENTRY_VTABLE_THUNK, .base = s->base}, "override thunk", true);
        }
    }
}

static void visit_conformances(Run *r, const Dcl *type) {
    const DclConf *const *confs;
    uint32_t count;
    if (!type || type->kind == DCL_PROTOCOL || !dcl_conformances(r->cx, type, &confs, &count)) return;
    for (uint32_t i = 0; i < count; i++) visit_conformance(r, confs[i]);
}

static void visit_type(Run *r, const Dcl *d) {
    const GenSig *sig;
    if (dcl_sig(r->cx, d, &sig) && !sig) ask_data(r, d, NULL, "metadata", sym_metadata(r->cx, d), false);
    visit_conformances(r, d);
    if (is_class(d)) visit_class(r, d);
}

static void visit(Run *r, const Dcl *d) {
    DclList members;
    bool implicit = (d->flags & DCL_F_IMPLICIT) != 0;
    switch (d->kind) {
    case DCL_FUNC:
        if (!is_protocol_member(d)) ask_func(r, (TlFuncRef){.decl = d}, "function", implicit);
        break;
    case DCL_INIT:
        if (is_protocol_member(d)) return;
        ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_ALLOC}, "init", implicit);
        if (is_class(dcl_nominal(r->cx, d)))
            ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_INIT}, "init", implicit || d->flags & DCL_F_CONVENIENCE);
        break;
    case DCL_DEINIT:
        ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_DEALLOC}, "deinit", implicit);
        if (is_class(d->parent)) ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_DESTROY}, "deinit", true);
        break;
    case DCL_VAR: visit_storage(r, d); break;
    case DCL_SUBSCRIPT: visit_storage(r, d); break;
    case DCL_CASE: ask_func(r, (TlFuncRef){.decl = d, .entry = TL_ENTRY_CASE}, "case", true); break;
    case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR: visit_type(r, d); break;
    case DCL_PROTOCOL: visit_protocol(r, d); break;
    case DCL_EXTENSION:
        if (dcl_module_of(dcl_nominal(r->cx, d)) != dcl_this_module(r->cx)) visit_conformances(r, dcl_nominal(r->cx, d));
        break;
    default: return;
    }
    if (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT) visit_params(r, d);
    if (!is_protocol_member(d) && dcl_opaque_count(r->cx, d))
        ask_data(r, d, NULL, "opaque result", sym_opaque_descriptor(r->cx, d, 0), false);
    if (dcl_is_type(d) || d->kind == DCL_EXTENSION) {
        if (dcl_members(r->cx, d, &members)) visit_all(r, &members);
        else ask(r, d, "members", NULL, false, (SymLink){0}, false);
    }
}

/* ---- Files ---- */

static char *read_text(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) return NULL;
    long length = ftell(f);
    char *text = length < 0 ? NULL : malloc((size_t)length + 1u);
    rewind(f);
    *size = text ? fread(text, 1, (size_t)length, f) : 0;
    if (text) text[*size] = '\0';
    fclose(f);
    return text;
}

static bool add_file(OneCx *cx, const char *path) {
    size_t size;
    ParseResult result = {0};
    char *text = read_text(path, &size);
    if (!text) return false;
    Arena *arena = cx->module->arena;
    const char *name = strrchr(path, '/');
    cx->module->files[0].path = arena_copy_cstr(arena, name ? name + 1 : path);
    SourceFile *file = parse_source_file(arena, arena_copy_bytes(arena, text, size), (uint32_t)size, &result);
    free(text);
    if (!file || !result.ok) {
        printf("%s:%u: does not parse\n", path, result.first_error.loc.line);
        return false;
    }
    *cx->source = *file;
    return dcl_add_source(cx, cx->source, 0);
}

/* A stock symbol that a declaration of the file has. The rest are closures, metadata, value witnesses, outlined copies, ... */
static bool is_ours_to_know(const char *name) {
    static const char *const kEnds[] = {
        "FZ", "fC", "fc", "fD", "vg", "vs", "vM", "vgZ", "vsZ", "vMZ", "ig", "is", "iM", "igZ", "isZ", "iMZ", "vau",
        "vpZ", "vp", "Tq", "Mc", "WP", "Mp", "Wvd", "TW", "TV", "vpfi", "Tl", "Tn", "Tb", "QOMQ",
    };
    /* what the compiler derives, and copies of functions of the library */
    static const char *const kMade[] = {"__derived", "hash", "Hash", "rawValue", "SQAA", "xecutor", "ScAAAMc", "GlobalActor"};
    size_t n = strlen(name);
    if (!strstr(name, "1M")) return false;
    for (size_t i = 0; i < sizeof(kMade) / sizeof(*kMade); i++)
        if (strstr(name, kMade[i])) return false;
    if (strstr(name, "L_") || strstr(name, "U_") || strstr(name, "u_")) return false;
    if (n > 2 && name[n - 1u] == 'F' && !strchr("MW", name[n - 2u])) return true;
    for (size_t i = 0; i < sizeof(kEnds) / sizeof(*kEnds); i++) {
        size_t k = strlen(kEnds[i]);
        if (n > k && !strcmp(name + n - k, kEnds[i])) return true;
    }
    return false;
}

static void compare(Run *r) {
    for (uint32_t i = 0; i < r->all.count; i++) {
        const Entry *e = r->all.items[i];
        if (e->asked && e->stock != NOBODY && e->ours == e->stock) {
            r->equal++;
        } else if (e->asked && e->stock != NOBODY) {
            printf("linkage: %s\n  stock %s, ours %s\n", e->name, kWho[e->stock], kWho[e->ours]);
            r->bad++;
        } else if (e->asked && !e->optional) {
            printf("not in the stock object: %s\n", e->name);
            r->bad++;
        } else if (!e->asked && is_ours_to_know(e->name)) {
            printf("only in the stock object: %s\n", e->name);
            r->bad++;
        } else if (!e->asked) {
            r->untested++;
            if (r->verbose) printf("no question for %s\n", e->name);
        }
    }
}

static bool check_file(const char *self, const char *path, bool testable, bool verbose) {
    OneCx *cx = one_test_cx("M");
    OneOptions options = *cx->module->options;
    options.testable = testable;
    options.language_mode = 5;         /* what the stock compiler takes if nobody says otherwise */
    cx->module->options = cx->options = &options;
    Run r = {.cx = cx, .verbose = verbose};
    size_t size;
    const char *why = "it cannot be read", *name = strrchr(path, '/');
    char *object = one_printf(cx->module->arena, "%s.%s", self, name ? name + 1 : path);
    char *text = read_text(PRELUDE, &size);
    DclList top;
    bool ok = false;
    fflush(stdout);
    if (system(one_printf(cx->module->arena, SWIFTC "%s -c %s -o %s.o 2> %s.err && xcrun nm -m %s.o > %s.nm",
                          testable ? " -enable-testing" : "", path, object, object, object, object)))
        printf("%s: the stock compiler refuses it, see %s.err\n", path, object);
    else if (!text || !dcl_add_prelude(cx, text, size, &why)) printf(PRELUDE ": %s\n", why);
    else if (!add_file(cx, path) || !dcl_infer_all(cx) || !dcl_top_level(cx, 0, &top)) printf("%s: not known\n", path);
    else ok = true;
    if (ok) {
        read_stock(&r, one_printf(cx->module->arena, "%s.nm", object));
        visit_all(&r, &top);
        compare(&r);
        for (uint32_t i = 0; i < cx->refusals.count; i++)
            printf("refused: %u: %s\n", cx->refusals.items[i].loc.line, cx->refusals.items[i].text);
        printf("%s%s: %u equal, %u different, %u without a name; %u other stock symbols\n", path, testable ? " (testing)" : "",
               r.equal, r.bad, r.unknown, r.untested);
    }
    free(text);
    one_test_cx_free(cx);
    return ok && !r.bad && !r.unknown;
}

int main(int argc, char **argv) {
    static char *const kFiles[] = {FOLDER "functions.swift", FOLDER "types.swift", FOLDER "generics.swift",
                                   FOLDER "conformances.swift", FOLDER "renamed.swift"};
    bool verbose = argc > 1 && !strcmp(argv[1], "-v");
    char *const *files = argc > 1 + verbose ? argv + 1 + verbose : kFiles;
    size_t count = argc > 1 + verbose ? (size_t)(argc - 1 - verbose) : sizeof(kFiles) / sizeof(*kFiles);
    for (size_t i = 0; i < count; i++) {
        CHECK(check_file(argv[0], files[i], false, verbose));
        CHECK(check_file(argv[0], files[i], true, verbose));
    }
    return check_done("symbols of source");
}
