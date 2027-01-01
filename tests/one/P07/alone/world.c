/* world.c: see world.h. */
#include "world.h"

#include <stdlib.h>

typedef struct Row {
    DclKind kind;
    const char *parent, *name;       /* the full name of a function here, "f(_:)" */
    const char *type;                /* functions: without self; a class: its superclass */
    const char *sig;
    uint32_t flags;
} Row;

#define TYPE(kind, parent, name, sig) {kind, parent, name, NULL, sig, 0}
static const Row rows[] = {
    {DCL_MODULE, NULL, "Swift", NULL, NULL, 0},
    {DCL_MODULE, NULL, "_Concurrency", NULL, NULL, 0},
    {DCL_MODULE, NULL, "M", NULL, NULL, 0},
    {DCL_PROTOCOL, "Swift", "Copyable", NULL, NULL, DCL_F_MARKER},
    {DCL_PROTOCOL, "Swift", "Escapable", NULL, NULL, DCL_F_MARKER},
    {DCL_PROTOCOL, "Swift", "Sendable", NULL, NULL, DCL_F_MARKER},
    TYPE(DCL_PROTOCOL, "Swift", "Error", NULL),
    TYPE(DCL_PROTOCOL, "Swift", "Hashable", NULL),
    TYPE(DCL_STRUCT, "Swift", "Int", NULL),
    {DCL_VAR, "Swift.Int", "_value", "Builtin.Int64", NULL, 0},
    {DCL_FUNC, "Swift.Int", "+", "(Swift.Int, Swift.Int) -> Swift.Int", NULL, DCL_F_STATIC},
    TYPE(DCL_STRUCT, "Swift", "Bool", NULL),
    {DCL_VAR, "Swift.Bool", "_value", "Builtin.Int1", NULL, 0},
    TYPE(DCL_STRUCT, "Swift", "Double", NULL),
    {DCL_VAR, "Swift.Double", "_value", "Builtin.FPIEEE64", NULL, 0},
    TYPE(DCL_STRUCT, "Swift", "String", NULL),
    {DCL_VAR, "Swift.String", "_count", "Swift.Int", NULL, 0},
    {DCL_VAR, "Swift.String", "_object", "Builtin.NativeObject", NULL, 0},
    TYPE(DCL_ENUM, "Swift", "Optional", "<$0_0>"),
    {DCL_CASE, "Swift.Optional", "none", "() -> Swift.Optional<$0_0>", NULL, 0},
    {DCL_CASE, "Swift.Optional", "some", "($0_0) -> Swift.Optional<$0_0>", NULL, 0},
    TYPE(DCL_CLASS, "Swift", "KeyPath", "<$0_0, $0_1>"),
    {DCL_PROTOCOL, "_Concurrency", "Actor", NULL, NULL, DCL_F_CLASS_BOUND},

    TYPE(DCL_STRUCT, "M", "S", NULL),
    {DCL_VAR, "M.S", "n", "Swift.Int", NULL, 0},
    {DCL_VAR, "M.S", "s", "Swift.String", NULL, 0},
    {DCL_INIT, "M.S", "init(n:s:)", "(Swift.Int, Swift.String) -> M.S", NULL, 0},
    TYPE(DCL_STRUCT, "M", "Box", "<$0_0>"),
    {DCL_VAR, "M.Box", "value", "$0_0", NULL, 0},
    TYPE(DCL_ENUM, "M", "E", NULL),
    {DCL_CASE, "M.E", "a", "(M.C) -> M.E", NULL, 0},
    {DCL_CASE, "M.E", "b", "() -> M.E", NULL, 0},
    {DCL_CASE, "M.E", "c", "(Swift.Int) -> M.E", NULL, 0},
    TYPE(DCL_ENUM, "M", "Tree", NULL),
    {DCL_CASE, "M.Tree", "leaf", "() -> M.Tree", NULL, 0},
    {DCL_CASE, "M.Tree", "node", "(M.Tree) -> M.Tree", NULL, DCL_F_INDIRECT},
    TYPE(DCL_ENUM, "M", "Oops", NULL),
    {DCL_CASE, "M.Oops", "bad", "() -> M.Oops", NULL, 0},
    TYPE(DCL_CLASS, "M", "C", NULL),
    {DCL_VAR, "M.C", "n", "Swift.Int", NULL, 0},
    {DCL_VAR, "M.C", "next", "Swift.Optional<M.C>", NULL, 0},
    {DCL_FUNC, "M.C", "set(_:)", "(Swift.Int) -> ()", NULL, 0},
    {DCL_FUNC, "M.C", "set(_:)", "(Swift.String) -> ()", NULL, 0},
    {DCL_FUNC, "M.C", "set(_:)", "(Swift.String) -> ()", NULL, DCL_F_STATIC},
    {DCL_SUBSCRIPT, "M.C", "subscript(_:)", "(Swift.Int) -> Swift.String", NULL, 0},
    {DCL_INIT, "M.C", "init()", "() -> M.C", NULL, 0},
    {DCL_CLASS, "M", "D", "M.C", NULL, 0},
    {DCL_VAR, "M.D", "x", "Swift.Int", NULL, 0},
    TYPE(DCL_ACTOR, "M", "A", NULL),
    TYPE(DCL_PROTOCOL, "M", "P", NULL),
    {DCL_FUNC, "M.P", "run()", "() -> ()", NULL, 0},
    {DCL_VAR, "M.P", "size", "Swift.Int", NULL, 0},
    {DCL_INIT, "M.P", "init()", "() -> $0_0", NULL, 0},
    {DCL_PROTOCOL, "M", "Obj", NULL, NULL, DCL_F_CLASS_BOUND | DCL_F_OBJC},
    {DCL_FUNC, "M.Obj", "tick()", "() -> ()", NULL, DCL_F_OBJC | DCL_F_OPTIONAL},
    {DCL_VAR, "M", "counter", "Swift.Int", NULL, 0},
    {DCL_VAR, "M", "name", "Swift.String", NULL, 0},
    {DCL_FUNC, "M", "shape()", "() -> Swift.Int", NULL, 0},
    {DCL_FUNC, "M", "two(_:)", "(Swift.Int) -> ()", NULL, 0},
    {DCL_FUNC, "M", "two(_:)", "(Swift.Bool) -> ()", NULL, 0},
};
enum { ROWS = sizeof rows / sizeof *rows, MOST = ROWS * 4 };

/* type, protocol */
static const char *const conformances[][2] = {
    {"Swift.Int", "Swift.Hashable"}, {"Swift.String", "Swift.Hashable"}, {"M.Oops", "Swift.Error"}, {"M.S", "M.P"},
    {"M.C", "M.P"}, {"M.C", "M.Obj"}, {"M.Box", "M.P"}, {"M.A", "_Concurrency.Actor"},
};
enum { CONFS = sizeof conformances / sizeof *conformances };

typedef struct Fake {
    Dcl d;
    const Row *row;                      /* NULL: made during the test */
    const char *full;
    const Ty *type;
    const Dcl *accessors[DCL_ACC_COUNT];
} Fake;

static Fake *fakes;
static uint32_t fake_count;
static DclConf stated[CONFS];

static Fake *fake(const Dcl *d) { return &fakes[d->id]; }

static const char *full_name(OneCx *cx, const char *parent, const char *name) {
    return parent ? one_printf(cx->module->arena, "%s.%s", parent, name) : name;
}

const Dcl *world_named(const char *name) {
    for (uint32_t i = 0; i < ROWS; i++) if (!strcmp(fakes[i].full, name)) return &fakes[i].d;
    return NULL;
}
const Ty *world_ty(OneCx *cx, const char *text) {
    const char *why = NULL, *p = text;
    const Ty *ty = ty_parse(cx, &p, NULL, &why);
    if (!ty_known(ty) || *p) { fprintf(stderr, "the type %s: %s\n", text, why ? why : p); exit(1); }
    return ty;
}

OneCx *world_new(void) {
    OneCx *cx = one_test_cx("M");
    fakes = calloc(MOST, sizeof *fakes);
    fake_count = 0;
    for (uint32_t i = 0; i < ROWS; i++) {
        const Row *row = &rows[i];
        Fake *f = &fakes[fake_count];
        f->row = row;
        f->full = full_name(cx, row->parent, row->name);
        const Dcl *parent = row->parent ? world_named(row->parent) : NULL;
        const char *base = row->name + (*row->name == '(' ? 1 : strcspn(row->name, "("));
        f->d = (Dcl){.kind = row->kind, .flags = row->flags, .name = sv_make(row->name, (uint32_t)(base - row->name)),
                     .parent = parent, .id = fake_count++, .file = UINT32_MAX, .access = DCL_PUBLIC};
        if ((row->kind == DCL_FUNC || row->kind == DCL_INIT) && (row->flags & DCL_F_THROWS)) f->d.flags |= DCL_F_THROWS;
    }
    for (uint32_t i = 0; i < CONFS; i++) {
        stated[i] = (DclConf){.type = world_named(conformances[i][0]), .proto = world_named(conformances[i][1]),
                              .where = world_named(conformances[i][0])};
        (void)dcl_sig(cx, stated[i].type, &stated[i].sig);
    }
    return cx;
}
void world_free(OneCx *cx) {
    one_test_cx_free(cx);
    free(fakes);
}

/* ---- dcl.h ---- */

const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    for (d = d->parent; d && !dcl_is_type(d) && d->kind != DCL_PROTOCOL; d = d->parent) {}
    return d;
}
const Dcl *dcl_module_of(const Dcl *d) { while (d->parent) d = d->parent; return d; }
const Dcl *dcl_this_module(OneCx *cx) { (void)cx; return world_named("M"); }
const Dcl *dcl_module(OneCx *cx, StrView name) {
    (void)cx;
    for (uint32_t i = 0; i < 3; i++) if (sv_eq(fakes[i].d.name, name)) return &fakes[i].d;
    return NULL;
}
bool dcl_is_local(const Dcl *d) { return !fake(d)->full; }
const char *dcl_full_name(OneCx *cx, const Dcl *d) { (void)cx; return fake(d)->full; }

bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    *out = NULL;
    for (; d; d = d->parent) {
        const char *text = d->kind == DCL_PROTOCOL
            ? one_printf(cx->arena, "<$0_0 where $0_0: %s>", fake(d)->full) : fake(d)->row ? fake(d)->row->sig : NULL;
        const char *why = NULL;
        if (!text) continue;
        *out = ty_parse_sig(cx, &text, &why);
        return *out != NULL;
    }
    return true;
}
const Ty *dcl_self_type(OneCx *cx, const Dcl *d) {
    const GenSig *sig = NULL;
    if (d->kind == DCL_PROTOCOL) return ty_param(cx, 0, 0, false);
    const char *text = fake(d)->full, *why = NULL;
    if (!dcl_sig(cx, d, &sig)) return ty_unknown(cx);
    if (fake(d)->row->sig) text = one_printf(cx->arena, "%s%s", text, fake(d)->row->sig);
    return ty_parse(cx, &text, sig, &why);
}
const Ty *dcl_type(OneCx *cx, const Dcl *d) {
    Fake *f = fake(d);
    if (f->type) return f->type;
    if (!f->row || d->kind == DCL_MODULE) return ty_unknown(cx);
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL) return dcl_self_type(cx, d);
    const GenSig *sig = NULL;
    const char *text = f->row->type, *why = NULL;
    if (!dcl_sig(cx, d, &sig)) return ty_unknown(cx);
    return f->type = ty_parse(cx, &text, sig, &why);
}
bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count) {
    const Ty *f = dcl_type(cx, d);
    if (!ty_is(f, TY_FUNC)) return false;
    DclParam *params = ONE_NEW_N(cx->arena, DclParam, f->as.func.param_count + 1u);
    for (uint32_t i = 0; i < f->as.func.param_count; i++) params[i].type = f->as.func.params[i].type;
    *out = params;
    *count = f->as.func.param_count;
    return true;
}
bool dcl_superclass(OneCx *cx, const Dcl *cls, const Ty **out) {
    const char *text = fake(cls)->row->type;
    *out = text ? world_ty(cx, text) : NULL;
    return true;
}
bool dcl_proto_family(OneCx *cx, const Dcl *proto, DclList *out, bool *class_bound) {
    const Dcl **one = ONE_NEW(cx->arena, const Dcl *);
    *one = proto;
    *out = (DclList){one, 1};
    *class_bound = false;
    return true;
}
bool dcl_proto_reqs(OneCx *cx, const Dcl *proto, const GenReq **out, uint32_t *count) {
    (void)cx; (void)proto;
    *out = NULL;
    *count = 0;
    return true;
}
const GenSig *dcl_opaque_sig(OneCx *cx, const Dcl *owner) { (void)cx; (void)owner; return NULL; }
static const Ty *shape_is;                                  /* what is behind M.shape() */
bool dcl_set_opaque(OneCx *cx, const Dcl *owner, const Ty *const *types, uint32_t count) {
    (void)cx;
    if (strcmp(fake(owner)->full, "M.shape()") || count != 1) return false;
    shape_is = types[0];
    return true;
}
const Ty *dcl_opaque_underlying(OneCx *cx, const Dcl *owner, uint32_t index) {
    (void)cx;
    return !strcmp(fake(owner)->full, "M.shape()") && !index ? shape_is : NULL;
}
DclIso dcl_isolation(OneCx *cx, const Dcl *d) { (void)cx; (void)d; return (DclIso){0}; }

const Dcl *dcl_find_type(OneCx *cx, const char *module, const char *path) {
    const Dcl *d = world_named(one_printf(cx->arena, "%s.%s", module, path));
    return d && (dcl_is_type(d) || d->kind == DCL_PROTOCOL) ? d : NULL;
}
const Dcl *dcl_find(OneCx *cx, const char *module, const char *type, const char *name, const char *type_text) {
    const char *full = type && *type ? one_printf(cx->arena, "%s.%s.%s", module, type, name)
                                     : one_printf(cx->arena, "%s.%s", module, name);
    const Dcl *found = NULL;
    for (uint32_t i = 0; i < ROWS; i++) {
        if (strcmp(fakes[i].full, full) != 0) continue;
        const char *bare = strchr(full, '(') ? strchr(full, '(') : full + strlen(full);
        if (bare[0] == '\0' && !fakes[i].row->parent) continue;
        if (type_text && strcmp(ty_str(cx, dcl_type(cx, &fakes[i].d)), type_text) != 0) continue;
        if (found) return NULL;
        found = &fakes[i].d;
    }
    return found;
}
bool dcl_lookup(OneCx *cx, const Dcl *nominal, StrView name, DclList *out) {
    ONE_VEC(const Dcl *) list = {0};
    for (uint32_t i = 0; i < ROWS; i++) {
        if (fakes[i].d.parent == nominal && sv_eq(fakes[i].d.name, name)) *ONE_PUSH(cx->arena, &list) = &fakes[i].d;
    }
    *out = (DclList){list.items, list.count};
    return true;
}
const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    static const char *const names[] = {
#define X(id, module, name) module "." name,
        DCL_KNOWN_TYPES(X)
#undef X
    };
    (void)cx;
    return which < sizeof names / sizeof *names ? world_named(names[which]) : NULL;
}

static bool is_field(const Dcl *d) { return d->kind == DCL_VAR; }
static bool is_case(const Dcl *d) { return d->kind == DCL_CASE; }
static bool is_any(const Dcl *d) { return d->kind != DCL_ACCESSOR; }
static bool list(OneCx *cx, const Dcl *type, bool (*wanted)(const Dcl *), DclList *out) {
    ONE_VEC(const Dcl *) found = {0};
    for (uint32_t i = 0; i < ROWS; i++) {
        if (fakes[i].d.parent == type && wanted(&fakes[i].d)) *ONE_PUSH(cx->arena, &found) = &fakes[i].d;
    }
    *out = (DclList){found.items, found.count};
    return true;
}
bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out) { return list(cx, type, is_field, out); }
bool dcl_cases(OneCx *cx, const Dcl *type, DclList *out) { return list(cx, type, is_case, out); }
bool dcl_members(OneCx *cx, const Dcl *type, DclList *out) { return list(cx, type, is_any, out); }

bool dcl_storage(OneCx *cx, const Dcl *d, DclStorage *out) {
    (void)cx; (void)d;
    *out = (DclStorage){.stored = true, .settable = true};
    return true;
}
const Dcl *dcl_accessor(OneCx *cx, const Dcl *storage, DclAcc which) {
    static const char *const names[] = {"get", "set", "modify", "read"};
    Fake *of = fake(storage);
    if (which > DCL_READ) return NULL;
    if (!of->accessors[which]) {
        Fake *f = &fakes[fake_count];
        f->d = (Dcl){.kind = DCL_ACCESSOR, .parent = storage, .acc = which, .id = fake_count++, .file = UINT32_MAX};
        f->full = full_name(cx, of->full, names[which]);
        of->accessors[which] = &f->d;
    }
    return of->accessors[which];
}
const Dcl *dcl_add_fact(OneCx *cx, const Dcl *like, const Ty *type, const GenSig *sig, const DclParam *params,
                        uint32_t param_count, const TyRefKind *ref, DclIso iso) {
    (void)cx; (void)sig; (void)params; (void)param_count; (void)ref; (void)iso;
    if (fake_count == MOST) return NULL;
    Fake *f = &fakes[fake_count];
    f->d = *like;
    f->d.id = fake_count++;
    f->type = type;
    return &f->d;
}
bool dcl_add_source(OneCx *cx, SourceFile *file, uint32_t index) { (void)cx; (void)index; return file != NULL; }

bool dcl_find_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out) {
    (void)cx;
    *out = NULL;
    for (uint32_t i = 0; i < CONFS; i++) if (stated[i].type == type && stated[i].proto == proto) *out = &stated[i];
    return true;
}

/* ---- tl.h ---- */

static TlClass together(OneCx *cx, const Ty *const *parts, uint32_t count, const GenSig *sig) {
    TlClass c = {.known = true, .trivial = true, .copyable = true};
    for (uint32_t i = 0; i < count; i++) {
        TlClass p = tl_class(cx, parts[i], sig);
        c.known &= p.known;
        c.trivial &= p.trivial;
        c.address_only |= p.address_only;
    }
    return c;
}

bool tl_parts(OneCx *cx, const Ty *t, const GenSig *in, const Ty *const **types, uint32_t *count) {
    ONE_VEC(const Ty *) parts = {0};
    if (t->kind == TY_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.count; i++) *ONE_PUSH(cx->arena, &parts) = t->as.tuple.elems[i].type;
    } else if (t->kind == TY_NOMINAL && t->as.nominal.decl->kind == DCL_STRUCT) {
        DclList fields;
        dcl_fields(cx, t->as.nominal.decl, &fields);
        for (uint32_t i = 0; i < fields.count; i++) {
            *ONE_PUSH(cx->arena, &parts) = ty_of_member(cx, t, fields.items[i], in);
        }
    }
    *types = parts.items;
    *count = parts.count;
    return true;
}

static TlClass class_of_enum(OneCx *cx, const Ty *t, const GenSig *sig) {
    DclList cases;
    ONE_VEC(const Ty *) parts = {0};
    dcl_cases(cx, t->as.nominal.decl, &cases);
    for (uint32_t i = 0; i < cases.count; i++) {
        if (cases.items[i]->flags & DCL_F_INDIRECT) return (TlClass){.known = true, .copyable = true};
        const Ty *f = ty_of_member(cx, t, cases.items[i], sig);
        if (ty_is(f, TY_FUNC) && f->as.func.param_count) *ONE_PUSH(cx->arena, &parts) = f->as.func.params[0].type;
    }
    return together(cx, parts.items, parts.count, sig);
}

TlClass tl_class(OneCx *cx, const Ty *t, const GenSig *sig) {
    const TlClass trivial = {.known = true, .trivial = true, .copyable = true};
    const TlClass managed = {.known = true, .copyable = true};
    bool managed_function;
    TlClass open = managed, ref = managed;
    open.address_only = true;
    ref.single_ref = true;
    const Ty *const *parts;
    uint32_t count;
    switch (t->kind) {
    case TY_BUILTIN:
        return sv_eq_cstr(t->as.builtin, "NativeObject") || sv_eq_cstr(t->as.builtin, "BridgeObject") ? ref : trivial;
    case TY_NOMINAL:
        if (t->as.nominal.decl->kind == DCL_CLASS || t->as.nominal.decl->kind == DCL_ACTOR) return ref;
        if (t->as.nominal.decl->kind == DCL_ENUM) return class_of_enum(cx, t, sig);
        break;
    case TY_TUPLE: break;
    case TY_LFUNC:
        managed_function = (t->as.lfunc->rep == IR_REP_THICK && !t->as.lfunc->noescape) ||
                           t->as.lfunc->rep == IR_REP_BLOCK;
        return managed_function ? managed : trivial;
    case TY_METATYPE: case TY_EXIST_META: return trivial;
    case TY_EXIST:
        if (t->as.exist.any_object) return ref;
        return t->as.exist.proto_count == 1 && dcl_is_known(cx, t->as.exist.protos[0], DCL_K_ERROR) ? ref : open;
    case TY_OPENED: return t->as.opened.exist->as.exist.any_object ? ref : open;
    case TY_REF: return t->as.ref.kind == TY_REF_UNMANAGED ? trivial : open;
    default: return open;
    }
    tl_parts(cx, t, sig, &parts, &count);
    return together(cx, parts, count, sig);
}

TlPattern tl_of_decl(OneCx *cx, const Dcl *d) { (void)cx; (void)d; return tl_exact(); }

/* Good enough for closures of types that are not generic. */
const Ty *tl_lower(OneCx *cx, const Ty *t, TlPattern pattern) {
    if (t->kind == TY_METATYPE && t->meta == TY_META_NONE) {
        bool thin = !pattern.opaque && ty_decl(t->as.inner) && !ty_is_class(cx, t->as.inner, NULL);
        return ty_metatype_as(cx, t, thin ? TY_META_THIN : TY_META_THICK);
    }
    if (t->kind != TY_FUNC) return t;
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, t->as.func.param_count + 1u), result = {.ty = t->as.func.result};
    for (uint32_t i = 0; i < t->as.func.param_count; i++) {
        bool trivial = tl_class(cx, t->as.func.params[i].type, NULL).trivial;
        params[i] = (IrSlotTy){.ty = t->as.func.params[i].type, .conv = trivial ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
    }
    result.conv = tl_class(cx, result.ty, NULL).trivial ? IR_OUT_TRIVIAL : IR_OUT_OWNED;
    return ty_lfunc(cx, ir_sig(cx, &(IrSig){.rep = IR_REP_THICK,
                                            .params = params, .param_count = t->as.func.param_count,
                                            .results = &result, .result_count = ty_is_void(result.ty) ? 0 : 1}));
}
const IrSig *tl_sig_applied(OneCx *cx, const IrSig *func, uint32_t captures) {
    IrSig sig = *func;
    sig.rep = IR_REP_THICK;
    sig.param_count -= captures;
    return ir_sig(cx, &sig);
}
