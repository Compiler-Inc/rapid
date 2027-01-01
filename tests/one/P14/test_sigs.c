/*
 * test_sigs.c: the signatures of tl_sig_of against those of the stock compiler.
 *
 *     test_sigs <folder> [-v] <probe>...        <probe>.swift, <probe>.sig and <probe>.meth, see probe/get.sh
 *
 * Every declaration of the probe is asked for all functions it has. A function that stock has under the same name must
 * have the same signature. Counted are: equal, different, those we do not know, and the lines of stock that no
 * declaration stands for (closures, thunks for values, functions of the library).
 */
#include "probe.h"
#include "sil_text.h"

#include <stdlib.h>

typedef struct Line { const char *name, *type; bool used; } Line;
typedef struct Run {
    const char *known_text;            /* of known.txt */
    OneCx *cx;
    ONE_VEC(Line) stock;
    uint32_t equal, known, different, unknown, extra;
    bool verbose;
} Run;

/* ---- Names ---- */

/* Without generic parameters: "f<A>(_:)" and "G<>.w()" are "f(_:)" and "G.w()". */
static const char *plain_name(Arena *a, const char *s) {
    OneText out = {.arena = a};
    int depth = 0;
    for (; *s; s++) {
        bool opens = *s == '<' && (is_word(s[-1]) || depth);
        if (opens) depth++;
        else if (*s == '>' && depth) depth--;
        else if (!depth) one_text(&out, "%c", *s);
    }
    return text_of(&out);
}

static void put_labels(OneCx *cx, OneText *out, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    one_text(out, "(");
    if (dcl_params(cx, d, &params, &count)) {
        for (uint32_t i = 0; i < count; i++) {
            one_text(out, "%.*s:", params[i].label.len ? (int)params[i].label.len : 1,
                     params[i].label.len ? params[i].label.ptr : "_");
        }
    } else one_text(out, "?");             /* compare() counts it as unknown */
    one_text(out, ")");
}

static void put_context(OneCx *cx, OneText *out, const Dcl *owner) {
    if (!owner || owner->kind == DCL_MODULE) return;
    if (owner->kind == DCL_EXTENSION) owner = dcl_nominal(cx, owner);
    if (!owner) return;
    put_context(cx, out, owner->parent);
    one_text(out, "%.*s.", (int)owner->name.len, owner->name.ptr);
}

static const char *function_name(OneCx *cx, const Dcl *d, TlEntry entry) {
    static const char *const accs[DCL_ACC_COUNT] = {
        [DCL_GET] = "getter", [DCL_SET] = "setter", [DCL_MODIFY] = "modify", [DCL_READ] = "read",
        [DCL_WILL_SET] = "willset", [DCL_DID_SET] = "didset", [DCL_INIT_ACC] = "init",
        [DCL_ADDRESS] = "unsafeAddressor", [DCL_MUT_ADDRESS] = "unsafeMutableAddressor",
    };
    OneText out = {.arena = cx->arena};
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
    if (entity->flags & DCL_F_STATIC) one_text(&out, "static ");
    put_context(cx, &out, entity->parent);
    const Dcl *type = dcl_nominal(cx, d);
    bool object = type && (type->kind == DCL_CLASS || type->kind == DCL_ACTOR);
    if (d->kind == DCL_INIT) one_text(&out, "%s", object && entry == TL_ENTRY_ALLOC ? "__allocating_init" : "init");
    else if (d->kind == DCL_DEINIT) {
        one_text(&out, "%s", entry == TL_ENTRY_DESTROY || !object ? "deinit" :
                 entry == TL_ENTRY_ISOLATED_DEALLOC ? "__isolated_deallocating_deinit" : "__deallocating_deinit");
    } else one_text(&out, "%.*s", (int)entity->name.len, entity->name.ptr);
    if (d->kind == DCL_ACCESSOR) one_text(&out, ".%s", accs[d->acc]);
    else if (d->kind == DCL_FUNC || d->kind == DCL_INIT) put_labels(cx, &out, d);
    else if (d->kind == DCL_CASE) {
        const DclParam *params;
        uint32_t count;
        if (dcl_params(cx, d, &params, &count) && count) put_labels(cx, &out, d);
    }
    return text_of(&out);
}

/* ---- Comparing ---- */

/* known.txt: differences with a cause outside of tl_*.c, one in a line: name, tab, the signature that we give, tab, the
 * cause. Any other signature of that function is an error again. */
static bool is_known(const Run *r, const char *name, const char *got) {
    size_t n = strlen(name), g = strlen(got);
    for (const char *line = r->known_text; line && *line; line = strchr(line, '\n')) {
        if (*line == '\n' && !*++line) break;
        if (!strncmp(line, name, n) && line[n] == '\t' && !strncmp(line + n + 1, got, g) && line[n + 1 + g] == '\t') return true;
    }
    return false;
}

static void compare(Run *r, const char *name, TlFuncRef f) {
    OneCx *cx = r->cx;
    const char *want = NULL;
    const IrSig *sig = NULL;
    const char *got = NULL;
    uint32_t before = cx->refusals.count;
    for (uint32_t i = 0; i < r->stock.count; i++) {
        Line *l = &r->stock.items[i];
        if (l->used || strcmp(l->name, name) != 0) continue;
        if (!got) {
            sig = tl_sig_of(cx, f);
            got = sig ? sil_text(cx, sig) : "not known";
        }
        want = l->type;
        if (strcmp(want, got)) continue;
        l->used = true;
        r->equal++;
        return;
    }
    if (strstr(name, "(?)")) {
        r->unknown++;
        printf("UNKNOWN %s: its parameters are not known\n", name);
        return;
    }
    /* The name of a subscript does not tell which one it is: this one may have no such function in stock. */
    if (!want || (sig && strstr(name, "subscript."))) {
        r->extra++;
        if (r->verbose) printf("  no stock: %s\n", name);
        return;
    }
    if (sig) {
        bool known = is_known(r, name, got);
        known ? r->known++ : r->different++;
        printf("%s %s\n    got  %s\n    want %s\n", known ? "KNOWN TO DIFFER" : "DIFFERENT", name, got, want);
        return;
    }
    r->unknown++;
    const char *fact = dcl_why(cx, f.decl);
    const char *why = cx->refusals.count > before ? cx->refusals.items[before].text : fact && *fact ? fact : "no reason given";
    printf("UNKNOWN %s: %s\n    want %s\n", name, why, want);
}

static void compare_decl(Run *r, const Dcl *d, TlEntry entry) {
    compare(r, function_name(r->cx, d, entry), (TlFuncRef){.decl = d, .entry = entry});
}

static void compare_objc(Run *r, const Dcl *d) {
    TlEntry named = d->kind == DCL_INIT ? TL_ENTRY_INIT : TL_ENTRY_SELF;
    compare(r, one_printf(r->cx->arena, "@objc %s", function_name(r->cx, d, named)),
            (TlFuncRef){.decl = d, .entry = TL_ENTRY_OBJC});
}

static void default_arguments(Run *r, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(r->cx, d, &params, &count)) return;
    TlEntry named = d->kind == DCL_INIT ? TL_ENTRY_ALLOC : TL_ENTRY_SELF;
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].def == DCL_DEF_NONE) continue;
        compare(r, one_printf(r->cx->arena, "default argument %u of %s", i, function_name(r->cx, d, named)),
                (TlFuncRef){.decl = d, .entry = TL_ENTRY_DEFAULT_ARG, .index = i});
    }
}

static void storage(Run *r, const Dcl *d) {
    OneCx *cx = r->cx;
    for (uint32_t acc = 0; acc < DCL_ACC_COUNT; acc++) {
        const Dcl *a = dcl_accessor(cx, d, (DclAcc)acc);
        if (!a) continue;
        compare_decl(r, a, TL_ENTRY_SELF);
        if (acc == DCL_GET || acc == DCL_SET) compare_objc(r, a);
    }
    DclStorage st;
    if (d->kind != DCL_VAR || !dcl_storage(cx, d, &st) || !st.stored) return;
    const char *name = function_name(cx, d, TL_ENTRY_SELF);
    if (st.init && dcl_nominal(cx, d)) {
        compare(r, one_printf(cx->arena, "variable initialization expression of %s", name),
                (TlFuncRef){.decl = d, .entry = TL_ENTRY_STORED_INIT});
    }
    if (dcl_nominal(cx, d) && !(d->flags & DCL_F_STATIC)) return;
    compare(r, one_printf(cx->arena, "one-time initialization function for %.*s", (int)d->name.len, d->name.ptr),
            (TlFuncRef){.decl = d, .entry = TL_ENTRY_GLOBAL_INIT});
    compare(r, one_printf(cx->arena, "%s.unsafeMutableAddressor", name),
            (TlFuncRef){.decl = d, .entry = TL_ENTRY_ADDRESSOR});
}

static void functions(Run *r, const Dcl *d) {
    const Dcl *type = dcl_nominal(r->cx, d);
    bool object = type && (type->kind == DCL_CLASS || type->kind == DCL_ACTOR);
    switch (d->kind) {
    case DCL_FUNC:
        compare_decl(r, d, TL_ENTRY_SELF);
        compare_objc(r, d);
        default_arguments(r, d);
        return;
    case DCL_INIT:
        compare_decl(r, d, TL_ENTRY_ALLOC);
        if (object) compare_decl(r, d, TL_ENTRY_INIT);
        compare_objc(r, d);
        default_arguments(r, d);
        return;
    case DCL_DEINIT:
        if (object) compare_decl(r, d, TL_ENTRY_DESTROY);
        compare_decl(r, d, d->flags & DCL_F_ISOLATED_DEINIT ? TL_ENTRY_ISOLATED_DEALLOC : TL_ENTRY_DEALLOC);
        return;
    case DCL_CASE: compare_decl(r, d, TL_ENTRY_CASE); return;
    case DCL_VAR:
    case DCL_SUBSCRIPT: storage(r, d); return;
    default: return;
    }
}

/* ---- Conformances and requirements ---- */

static void requirement_types(Run *r, const Dcl *proto) {
    const DclReq *reqs;
    uint32_t count;
    if (!dcl_requirements(r->cx, proto, &reqs, &count)) return;
    static const char *const suffix[DCL_ACC_COUNT] = {
        [DCL_GET] = "!getter", [DCL_SET] = "!setter", [DCL_MODIFY] = "!modify", [DCL_READ] = "!read",
    };
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *d = reqs[i].decl;
        if (reqs[i].kind != DCL_REQ_FUNC) continue;
        const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
        const char *end = d->kind == DCL_ACCESSOR ? suffix[d->acc] : d->kind == DCL_INIT ? "!allocator" : "";
        compare(r, one_printf(r->cx->arena, "witness_method #%.*s.%.*s%s", (int)proto->name.len, proto->name.ptr,
                              (int)entity->name.len, entity->name.ptr, end ? end : ""),
                (TlFuncRef){.decl = d, .entry = d->kind == DCL_INIT ? TL_ENTRY_ALLOC : TL_ENTRY_SELF});
    }
}

static void class_methods(Run *r, const Dcl *cls) {
    const DclSlot *slots;
    uint32_t count;
    if (!dcl_vtable(r->cx, cls, &slots, &count)) return;
    static const char *const suffix[DCL_ACC_COUNT] = {
        [DCL_GET] = "!getter", [DCL_SET] = "!setter", [DCL_MODIFY] = "!modify", [DCL_READ] = "!read",
    };
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *d = slots[i].func;
        if (slots[i].removed) continue;
        const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
        const char *end = d->kind == DCL_ACCESSOR ? suffix[d->acc] :
                          d->kind == DCL_INIT ? (slots[i].allocating ? "!allocator" : "!initializer") : "";
        TlEntry entry = d->kind != DCL_INIT ? TL_ENTRY_SELF : slots[i].allocating ? TL_ENTRY_ALLOC : TL_ENTRY_INIT;
        compare(r, one_printf(r->cx->arena, "class_method #%.*s.%.*s%s", (int)cls->name.len, cls->name.ptr,
                              (int)entity->name.len, entity->name.ptr, end ? end : ""), (TlFuncRef){.decl = d, .entry = entry});
        if (d == slots[i].base) continue;
        const char *name = function_name(r->cx, d, entry);
        compare(r, one_printf(r->cx->arena, "vtable thunk for %s dispatching to %s",
                              function_name(r->cx, slots[i].base, entry), name),
                (TlFuncRef){.decl = d, .entry = TL_ENTRY_VTABLE_THUNK, .base = slots[i].base});
    }
}

static void witnesses(Run *r, const Dcl *type) {
    OneCx *cx = r->cx;
    const DclConf *const *confs;
    uint32_t count;
    if (!dcl_conformances(cx, type, &confs, &count)) return;
    for (uint32_t i = 0; i < count; i++) {
        const DclReq *reqs;
        uint32_t req_count;
        if (!dcl_requirements(cx, confs[i]->proto, &reqs, &req_count)) continue;
        for (uint32_t k = 0; k < req_count; k++) {
            if (reqs[k].kind != DCL_REQ_FUNC) continue;
            const Dcl *d = reqs[k].decl;
            TlEntry entry = d->kind == DCL_INIT ? TL_ENTRY_ALLOC : TL_ENTRY_SELF;
            compare(r, one_printf(cx->arena, "protocol witness for %s in conformance %.*s", function_name(cx, d, entry),
                                  (int)type->name.len, type->name.ptr),
                    (TlFuncRef){.decl = d, .entry = TL_ENTRY_WITNESS, .conf = confs[i]});
        }
    }
}

/* ---- What headers declare ---- */

static void foreign_function(Run *r, const Dcl *type, const Dcl *d) {
    OneCx *cx = r->cx;
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
    const struct SdkForeign *header = test_foreign(cx, d);
    bool factory = d->kind == DCL_INIT && header && (header->flags & SDK_FOREIGN_FACTORY);
    const char *part = d->kind == DCL_ACCESSOR ? (d->acc == DCL_GET ? "getter." : "setter.") : factory ? "allocator." :
                       d->kind == DCL_INIT ? "initializer." : "";
    compare(r, one_printf(cx->arena, "objc_method #%.*s.%.*s!%sforeign", (int)type->name.len, type->name.ptr,
                          (int)entity->name.len, entity->name.ptr, part),
            (TlFuncRef){.decl = d, .entry = factory ? TL_ENTRY_ALLOC : d->kind == DCL_INIT ? TL_ENTRY_INIT : TL_ENTRY_SELF,
                        .foreign = true});
}

static void foreign_methods(Run *r, const Dcl *type) {
    DclList members;
    if (!type || !dcl_members(r->cx, type, &members)) return;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (d->kind == DCL_FUNC || d->kind == DCL_INIT) foreign_function(r, type, d);
        if (d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT) continue;
        const Dcl *get = dcl_accessor(r->cx, d, DCL_GET), *set = dcl_accessor(r->cx, d, DCL_SET);
        if (get) foreign_function(r, type, get);
        if (set) foreign_function(r, type, set);
    }
}

static void imported(Run *r) {
    static const char *const types[] = {"OBase", "OProto", "OGen", "Blk"};
    static const char *const functions_of_c[] = {
        "c_int(_:_:_:)", "c_void()", "c_plain(_:_:_:)", "c_enum(_:_:)", "c_str(_:_:)", "c_fn(_:_:)", "c_blk(_:_:)",
        "c_blk_ne(_:)", "c_obj(_:_:_:_:)", "c_cf_get(_:)", "c_cf_ret(_:_:)", "CMyCreateThing(_:)", "CMyCopyThing(_:)",
        "CMyGetThing(_:)", "c_rect(_:_:)", "c_cls(_:)", "c_sel(_:)", "c_name(_:)", "c_ret(_:)",
    };
    OneCx *cx = r->cx;
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) foreign_methods(r, dcl_find_type(cx, "Imported", types[i]));
    for (size_t i = 0; i < sizeof functions_of_c / sizeof *functions_of_c; i++) {
        const Dcl *d = dcl_find(cx, "Imported", NULL, functions_of_c[i], NULL);
        if (d) compare(r, one_printf(cx->arena, "@objc %s", function_name(cx, d, TL_ENTRY_SELF)),
                       (TlFuncRef){.decl = d, .entry = TL_ENTRY_SELF, .foreign = true});
    }
}

static void walk(Run *r, const Dcl *d) {
    functions(r, d);
    if (d->kind == DCL_PROTOCOL) {
        if (d->flags & DCL_F_OBJC) foreign_methods(r, d);
        else requirement_types(r, d);
        return;
    }
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) class_methods(r, d);
    if (dcl_is_type(d)) witnesses(r, d);
    if (!dcl_is_type(d) && d->kind != DCL_EXTENSION) return;
    DclList members;
    if (!dcl_members(r->cx, d, &members)) return;
    for (uint32_t i = 0; i < members.count; i++) walk(r, members.items[i]);
}

/* ---- One probe ---- */

static void read_stock(Run *r, char *text) {
    Arena *a = r->cx->arena;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        char *type = tab + 1, *second = strchr(type, '\t');
        if (second) type = second + 1;          /* the symbol stands between them */
        *ONE_PUSH(a, &r->stock) = (Line){plain_name(a, line), stock_text(a, type), false};
    }
}

static bool read_lists(Run *r, const char *folder, const char *probe) {
    OneCx *cx = r->cx;
    size_t length;
    char *sigs = read_file(cx->arena, one_printf(cx->arena, "%s/probe/%s.sig", folder, probe), &length);
    char *methods = read_file(cx->arena, one_printf(cx->arena, "%s/probe/%s.meth", folder, probe), &length);
    if (sigs) read_stock(r, sigs);
    if (methods) read_stock(r, methods);
    return sigs != NULL;
}

static bool run_probe(const char *folder, const char *probe, uint32_t at_least, bool verbose) {
    Run r = {.cx = one_test_cx("M"), .verbose = verbose};
    OneOptions *options = (OneOptions *)(uintptr_t)r.cx->options;
    options->language_mode = 5;                     /* as in get.sh, where the compiler is not told any */
    options->evolution = !strcmp(probe, "g_resil");
    size_t length;
    r.known_text = read_file(r.cx->arena, one_printf(r.cx->arena, "%s/probe/known.txt", folder), &length);
    bool ok = open_probe(r.cx, folder, probe) && read_lists(&r, folder, probe);
    DclList top;
    if (ok && dcl_top_level(r.cx, 0, &top)) for (uint32_t i = 0; i < top.count; i++) walk(&r, top.items[i]);
    if (ok && !strcmp(probe, "e_objc")) imported(&r);
    uint32_t left = 0;
    for (uint32_t i = 0; i < r.stock.count; i++) {
        if (r.stock.items[i].used) continue;
        left++;
        if (verbose) printf("  not asked: %s\n", r.stock.items[i].name);
    }
    printf("%s: %u equal, %u different, %u known to differ, %u unknown; %u of ours are not in the list, %u of the list not matched\n", probe,
           r.equal, r.different, r.known, r.unknown, r.extra, left);
    if (r.equal < at_least) printf("%s: %u were equal before\n", probe, at_least);
    ok &= !r.different && r.equal >= at_least;
    one_test_cx_free(r.cx);
    return ok;
}

int main(int argc, char **argv) {
    /* How many signatures were equal: fewer means that something is not known any more. */
    static const struct { const char *name; uint32_t equal; } probes[] = {
        {"a_params", 147}, {"b_members", 315}, {"c_funcs", 61}, {"d_capt", 57}, {"e_objc", 211}, {"f_wit", 275},
        {"g_resil", 57}, {"h_more", 200}, {"i_main", 1}, {"j_objc2", 153}, {"k_rest", 301}, {"l_more", 199},
        {"m_slots", 39},
    };
    const char *folder = argc > 1 ? argv[1] : "tests/one/P14";
    bool verbose = argc > 2 && !strcmp(argv[2], "-v"), ok = true;
    int first = verbose ? 3 : 2;
    for (int i = first; i < argc; i++) ok &= run_probe(folder, argv[i], 1, verbose);
    for (size_t i = 0; first >= argc && i < sizeof probes / sizeof *probes; i++) ok &= run_probe(folder, probes[i].name, probes[i].equal, verbose);
    return ok ? 0 : 1;
}
