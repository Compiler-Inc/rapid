/*
 * names.c: takes stock symbols apart, has sym_*.c write them again and compares.
 *
 *     names [-n examples] [-k kind] [-f facts] tree...      output of swift-demangle -expand
 *
 * Each tree is a module of its own; `facts` has symbols of the libraries that say what their protocols demand.
 *
 * Every symbol counts as equal, different, not known (NULL from sym_*) or skipped (the harness has no model for it).
 * "assumed" are differences where a fact that no symbol shows, such as what a generic type demands of its parameters,
 * had to be made up: they say nothing about the mangler.
 */
#define _POSIX_C_SOURCE 200809L
#include "tests.h"
#include "tree.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef enum Verdict { V_EQUAL = 0, V_WRONG, V_ASSUMED, V_UNKNOWN, V_SKIPPED, V_COUNT } Verdict;
static const char *const kVerdicts[V_COUNT] = {"equal", "different", "assumed", "not known", "skipped"};

typedef struct Tally { const char *kind; uint32_t n[V_COUNT]; } Tally;
typedef ONE_VEC(Tally) Tallies;

static Tally *tally(Arena *arena, Tallies *t, const char *kind) {
    for (uint32_t i = 0; i < t->count; i++)
        if (strcmp(t->items[i].kind, kind) == 0) return &t->items[i];
    Tally *n = ONE_PUSH(arena, t);
    n->kind = arena_copy_cstr(arena, kind);
    return n;
}

static uint64_t nanos(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

/* ---- One name ---- */

static const char *entity_name(Conv *c, const Node *n) {
    TlEntry entry;
    const Dcl *d = conv_entity(c, n, &entry);
    if (c->skip) return NULL;
    if (d->kind == DCL_PARAM) return sym_func(c->cx, (TlFuncRef){.decl = d->parent, .entry = entry, .index = d->sub});
    if (d->kind == DCL_VAR && entry == TL_ENTRY_SELF) return sym_global(c->cx, d);
    if (d->kind == DCL_ACCESSOR && d->acc == DCL_MUT_ADDRESS && d->parent->kind == DCL_VAR)
        return sym_global_addressor(c->cx, d->parent);
    if (d->kind == DCL_SUBSCRIPT) {
        SymM *m = sym_begin(c->cx);
        sym_put_entity(m, d, TL_ENTRY_SELF);
        return sym_end(m);
    }
    if (d->kind == DCL_CASE) entry = TL_ENTRY_CASE;
    return sym_func(c->cx, (TlFuncRef){.decl = d, .entry = entry});
}

static const char *slot_name(Conv *c, const Node *n, bool descriptor) {
    TlEntry entry;
    const Dcl *d = conv_entity(c, n->child, &entry);
    if (c->skip) return NULL;
    return descriptor ? sym_method_descriptor(c->cx, d, entry != TL_ENTRY_INIT) : sym_dispatch_thunk(c->cx, d, entry != TL_ENTRY_INIT);
}

static const char *witness_name(Conv *c, const Node *n) {
    TlEntry entry;
    const DclConf *conf = conv_conf(c, n->child);
    Conv in = {.cx = c->cx};
    const Dcl *req = conf ? conv_entity(&in, nth(n, 1), &entry) : NULL;
    if (in.skip) c->skip = in.skip;
    c->guess |= in.guess;
    return c->skip ? NULL : sym_witness(c->cx, conf, req);
}

static const char *vtable_name(Conv *c, const Node *n) {
    TlEntry entry;
    const Dcl *func = conv_entity(c, n->child, &entry), *base = conv_entity(c, nth(n, 1), &entry);
    return c->skip ? NULL : sym_vtable_thunk(c->cx, func, base);
}

static const char *thunk_name(Conv *c, const Node *n) {
    const Node *sig_node = kid(n, "DependentGenericSignature");
    const Node *to = sig_node ? sig_node->next : n->child;
    const GenSig *sig = sig_node ? conv_sig(c, sig_node, NULL, NULL) : NULL;
    if (!is(bare_node(to), "ImplFunctionType") || !is(bare_node(to->next), "ImplFunctionType") || to->next->next) {
        c->skip = "form of the thunk";
        return NULL;
    }
    c->outer = sig;
    const IrSig *b = conv_lowered(c, bare_node(to)), *a = conv_lowered(c, bare_node(to->next));
    return c->skip ? NULL : sym_reabstraction(c->cx, a, b, sig, NULL);
}

static const char *keypath_name(Conv *c, const Node *n, uint32_t which) {
    IrKeyPathPart part = {0};
    const Node *sig_node = kid(n, "DependentGenericSignature"), *types = n->child;
    const GenSig *sig = sig_node ? conv_sig(c, sig_node, NULL, NULL) : NULL;
    c->outer = sig;
    TlEntry entry;
    if (which < 2u) {
        Conv in = {.cx = c->cx};
        part.decl = conv_entity(&in, types, &entry);
        if (in.skip) c->skip = in.skip;
        c->guess |= in.guess;
        types = types->next;
    }
    ONE_VEC(const Ty *) all = {0};
    for (; types; types = types->next)
        if (is(types, "Type")) *ONE_PUSH(c->cx->scratch, &all) = conv_type(c, types);
        else if (types != sig_node) c->skip = types->kind;
    if (c->skip || !all.count) return NULL;
    const Ty *root = all.items[0];
    if (which < 2u && all.count > 1u) {
        GenSig *plain = ONE_NEW(c->cx->scratch, GenSig);
        plain->param_count = all.count - 1u;
        Substs *subs = ONE_NEW(c->cx->scratch, Substs);
        subs->sig = plain;
        subs->types = all.items + 1;
        part.subs = subs;
    } else if (which >= 2u) {
        part.arg_types = all.items;
        part.arg_count = all.count;
    }
    IrKeyPath path = {.generics = sig, .root = root, .value = root, .parts = &part, .part_count = 1};
    return sym_keypath_accessor(c->cx, &path, 0, which);
}

static const char *once_name(Conv *c, const Node *n, bool token) {
    const Node *names = kid(n, "GlobalVariableOnceDeclList");
    Arena *a = c->cx->module->arena;
    const Dcl *context = conv_context(c, n->child, true);
    ONE_VEC(AstTuplePatElem) elems = {0};
    const Dcl *var = NULL;
    for (const Node *k = names ? names->child : NULL; k; k = k->next) {
        bool private = is(k, "PrivateDeclName");
        MkDcl *d = mk_dcl(c->cx, DCL_VAR, private ? nth(k, 1)->text : k->text, context);
        if (private) d->discriminator = k->child->text;
        else if (!is(k, "Identifier")) c->skip = k->kind;
        AstPattern *p = ONE_NEW(a, AstPattern);
        p->kind = PAT_IDENT;
        p->as.ident.name = d->d.name;
        *ONE_PUSH(a, &elems) = (AstTuplePatElem){.pat = p};
        if (!var) var = &d->d;
    }
    if (c->skip || !var) return NULL;
    AstPatternBinding *binding = ONE_NEW(a, AstPatternBinding);
    binding->pattern = ONE_NEW(a, AstPattern);
    binding->pattern->kind = PAT_TUPLE;
    binding->pattern->as.tuple.elems = elems.items;
    binding->pattern->as.tuple.elem_count = elems.count;
    AstDecl *ast = ONE_NEW(a, AstDecl);
    ast->kind = DECL_VAR;
    ast->as.var_decl.bindings = binding;
    ast->as.var_decl.binding_count = 1;
    mk(var)->d.ast = ast;
    return token ? sym_global_token(c->cx, var) : sym_global_once(c->cx, var);
}

/* Names of records that other files make are a type and some letters: the type is what is checked. */
static const char *type_record(Conv *c, const Node *n, const char *name) {
    const Node *type = bare_node(n->child);
    if (!is(n->child, "Type") || n->child->next || !type) {
        c->skip = n->kind;
        return NULL;
    }
    SymM *m = sym_begin(c->cx);
    if (is(type, "Protocol")) sym_put_protocol(m, conv_nominal(c, type));
    else sym_put_type(m, conv_type(c, type), NULL);
    const char *text = sym_end(m);
    size_t have = text ? strlen(text) : 0, want = strlen(name);
    if (c->skip || !text || want < have || want > have + 4u || strncmp(text, name, have) != 0) return text;
    return name;
}

static const char *lazy_table(Conv *c, const Node *n, bool cache) {
    Conf conf = {.kind = CONF_CONCRETE};
    conf.type = conv_type(c, n->child);
    conf.stated = conv_conf(c, nth(n, 1));
    if (c->skip) return NULL;
    conf.proto = conf.stated->proto;
    const char *name = sym_witness_table_access(c->cx, &conf);
    if (name && cache) ((char *)(uintptr_t)name)[strlen(name) - 1u] = 'L';
    return name;
}

static const char *requirement_name(Conv *c, const Node *n) {
    DclReq req = {.kind = DCL_REQ_BASE};
    const Dcl *proto;
    if (is(n, "AssociatedTypeDescriptor")) {
        const Node *ref = n->child;
        if (!is(ref, "DependentAssociatedTypeRef") || !nth(ref, 1)) {
            c->skip = "form of the associated type";
            return NULL;
        }
        proto = conv_nominal(c, nth(ref, 1));
        req.kind = DCL_REQ_ASSOC_TYPE;
        req.decl = mk_assoc(c->cx, proto, sv_from_cstr(ref->child->text));
        return c->skip ? NULL : sym_requirement(c->cx, proto, &req);
    }
    proto = conv_nominal(c, n->child);
    const Node *path = kid(n, "AssocTypePath"), *last = n->child;
    while (last->next) last = last->next;
    req.proto = conv_nominal(c, last);
    if (path) {
        req.kind = DCL_REQ_ASSOC_CONF;
        req.subject = ty_param(c->cx, 0, 0, false);
        for (const Node *k = path->child; k; k = k->next) {
            const Node *ref = is(k, "DependentAssociatedTypeRef") ? k : NULL;
            if (!ref || !nth(ref, 1)) {
                c->skip = "form of the associated type";
                return NULL;
            }
            const Dcl *owner = conv_nominal(c, nth(ref, 1));
            req.subject = ty_assoc(c->cx, req.subject, mk_assoc(c->cx, owner, sv_from_cstr(ref->child->text)), NULL);
        }
    }
    return c->skip ? NULL : sym_requirement(c->cx, proto, &req);
}

static const char *name_of(Conv *c, const Node *n, const char *name) {
    if (is(n, "ExplicitClosure") || is(n, "ImplicitClosure")) {
        const TtBody *b = conv_closure(c, n);
        return c->skip ? NULL : sym_closure(c->cx, b);
    }
    if (is(n, "EnumCase")) {
        TlEntry entry;
        const Dcl *d = conv_entity(c, n->child, &entry);
        if (c->skip) return NULL;
        return sym_enum_case(c->cx, d);
    }
    if (is(n, "ProtocolWitness")) return witness_name(c, n);
    if (is(n, "DispatchThunk")) return slot_name(c, n, false);
    if (is(n, "MethodDescriptor")) return slot_name(c, n, true);
    if (is(n, "VTableThunk")) return vtable_name(c, n);
    if (is(n, "ReabstractionThunkHelper")) return thunk_name(c, n);
    if (is(n, "FieldOffset")) {
        TlEntry entry;
        const Dcl *d = conv_entity(c, nth(n, 1), &entry);
        return c->skip ? NULL : sym_field_offset(c->cx, d);
    }
    if (is(n, "ProtocolConformanceDescriptor") || is(n, "ProtocolWitnessTable") || is(n, "ProtocolWitnessTablePattern")) {
        const DclConf *conf = conv_conf(c, n->child);
        if (c->skip) return NULL;
        return is(n, "ProtocolConformanceDescriptor") ? sym_conformance(c->cx, conf) : sym_witness_table(c->cx, conf);
    }
    if (is(n, "LazyProtocolWitnessTableAccessor")) return lazy_table(c, n, false);
    if (is(n, "LazyProtocolWitnessTableCacheVariable")) return lazy_table(c, n, true);
    if (is(n, "GlobalVariableOnceFunction")) return once_name(c, n, false);
    if (is(n, "GlobalVariableOnceToken")) return once_name(c, n, true);
    if (is(n, "KeyPathGetterThunkHelper")) return keypath_name(c, n, 0);
    if (is(n, "KeyPathSetterThunkHelper")) return keypath_name(c, n, 1);
    if (is(n, "KeyPathEqualsThunkHelper")) return keypath_name(c, n, 2);
    if (is(n, "KeyPathHashThunkHelper")) return keypath_name(c, n, 3);
    if (is(n, "OpaqueTypeDescriptor") && is(n->child, "OpaqueReturnTypeOf")) {
        TlEntry entry;
        const Dcl *d = conv_entity(c, n->child->child, &entry);
        return c->skip ? NULL : sym_opaque_descriptor(c->cx, d, 0);
    }
    if (is(n, "AssociatedTypeDescriptor") || is(n, "AssociatedConformanceDescriptor") || is(n, "BaseConformanceDescriptor"))
        return requirement_name(c, n);
    if (is(n, "ProtocolDescriptor")) {
        const Dcl *d = conv_nominal(c, n->child);
        return c->skip ? NULL : sym_protocol(c->cx, d);
    }
    if (is(n, "TypeMetadata") && is(bare_node(n->child)->child, "Module")) {
        const Dcl *d = conv_nominal(c, n->child);
        return c->skip ? NULL : sym_metadata(c->cx, d);
    }
    if (is(n->child, "Type")) return type_record(c, n, name);
    return entity_name(c, n);
}

/* The parts in front of the entity: what kind of variant of it this is. */
static const char *whole_name(Conv *c, const Node *root, const char *name) {
    const char *suffix = NULL;
    bool pointer = false, forwarder = false;
    const Node *n = root->child;
    for (; n; n = n->next) {
        if (is(n, "ObjCAttribute")) suffix = "To";
        else if (is(n, "AsyncFunctionPointer")) pointer = true;
        else if (is(n, "BackDeploymentThunk")) suffix = "Twb";
        else break;
    }
    if (is(n, "PartialApplyForwarder") && n->child && !n->child->next) {
        forwarder = true;
        n = n->child;
    }
    if (!n || (n->next && !is(n->next, "Suffix"))) {
        c->skip = n ? n->kind : "empty";
        return NULL;
    }
    const char *text = NULL;
    if (suffix) {
        TlEntry entry;
        const Dcl *d = conv_entity(c, n, &entry);
        if (c->skip) return NULL;
        text = strcmp(suffix, "To") == 0 ? sym_func(c->cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_OBJC, .foreign = true})
                                         : sym_back_deploy(c->cx, d);
    } else {
        text = name_of(c, n, name);
    }
    if (text && forwarder) text = sym_partial_apply(c->cx, text, 0);
    return pointer ? sym_async_pointer(c->cx, text) : text;
}

/* ---- All of them ---- */

char *read_file(Arena *arena, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = one_alloc(arena, (size_t)size + 1u);
    size_t got = fread(text, 1, (size_t)size, f);
    text[got] = '\0';
    fclose(f);
    return text;
}

static int by_count(const void *a, const void *b) {
    const Tally *x = a, *y = b;
    uint32_t n = x->n[V_WRONG] + x->n[V_UNKNOWN], k = y->n[V_WRONG] + y->n[V_UNKNOWN];
    return n != k ? (n < k ? 1 : -1) : strcmp(x->kind, y->kind);
}

typedef struct Run {
    Arena *arena;                   /* of the whole run */
    const char *facts, *only;
    uint32_t examples;
    Tallies kinds, reasons;
    uint32_t sum[V_COUNT];
    uint64_t spent;
} Run;

static void check(Run *r, OneCx *cx, const Sym *s) {
    char *name = arena_copy_cstr(cx->module->arena, s->name);
    char *dot = strchr(name, '.');
    if (dot) *dot = '\0';                   /* numbers that the back end adds */
    if (!s->root || !s->root->child) return;
    arena_reset(cx->scratch);
    conv_start(cx, s->root);
    Conv c = {.cx = cx};
    uint64_t start = nanos();
    const char *ours = whole_name(&c, s->root, name);
    r->spent += nanos() - start;
    const Node *what = s->root->child;
    while (what->next && !is(what->next, "Suffix")) what = what->next;
    Verdict v = c.skip ? V_SKIPPED : !ours ? V_UNKNOWN : strcmp(ours, name) == 0 ? V_EQUAL : c.guess ? V_ASSUMED : V_WRONG;
    r->sum[v]++;
    uint32_t shown = ++tally(r->arena, &r->kinds, what->kind)->n[v];
    if (v == V_SKIPPED) tally(r->arena, &r->reasons, c.skip)->n[v]++;
    bool show = r->only ? strcmp(r->only, what->kind) == 0 && v != V_SKIPPED && v != V_EQUAL : v == V_WRONG || v == V_UNKNOWN;
    if (show && shown <= r->examples) printf("%s: %s\n  %s\n  %s\n", kVerdicts[v], what->kind, name, ours ? ours : "-");
}

static void check_file(Run *r, const char *path) {
    OneCx *cx = one_test_cx("M");
    Syms facts = {0}, syms = {0};
    tree_reset();
    if (r->facts) tree_read(cx->module->arena, read_file(cx->module->arena, r->facts), &facts);
    tree_read(cx->module->arena, read_file(cx->module->arena, path), &syms);
    conv_facts(cx, &facts);
    conv_facts(cx, &syms);
    for (uint32_t i = 0; i < syms.v.count; i++) check(r, cx, &syms.v.items[i]);
    one_test_cx_free(cx);
}

static void report(Run *r) {
    uint32_t all = 0;
    qsort(r->kinds.items, r->kinds.count, sizeof(Tally), by_count);
    printf("%-44s", "");
    for (int v = 0; v < V_COUNT; v++) printf(" %9s", kVerdicts[v]);
    *ONE_PUSH(r->arena, &r->kinds) = (Tally){"all", {0}};
    memcpy(r->kinds.items[r->kinds.count - 1u].n, r->sum, sizeof(r->sum));
    for (uint32_t i = 0; i < r->kinds.count; i++) {
        printf("\n%-44s", r->kinds.items[i].kind);
        for (int v = 0; v < V_COUNT; v++) printf(" %9u", r->kinds.items[i].n[v]);
    }
    printf("\nskipped because of:");
    for (uint32_t i = 0; i < r->reasons.count; i++)
        printf(" %s %u;", r->reasons.items[i].kind, r->reasons.items[i].n[V_SKIPPED]);
    for (int v = 0; v < V_COUNT; v++) all += r->sum[v];
    printf("\n%.2f microseconds per symbol, the harness included\n", all ? (double)r->spent / 1000.0 / all : 0.0);
}

int names_main(int argc, char **argv) {
    Arena arena;
    arena_init(&arena, 0);
    Run r = {.arena = &arena, .examples = 3};
    int at = 1;
    for (; at + 1 < argc && argv[at][0] == '-'; at += 2) {
        if (argv[at][1] == 'n') r.examples = (uint32_t)atoi(argv[at + 1]);
        if (argv[at][1] == 'k') r.only = argv[at + 1];
        if (argv[at][1] == 'f') r.facts = argv[at + 1];
    }
    for (int i = at; i < argc; i++) check_file(&r, argv[i]);
    report(&r);
    arena_free(&arena);
    return r.sum[V_WRONG] ? 1 : 0;
}
