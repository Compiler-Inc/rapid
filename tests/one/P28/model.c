/* model.c: the types of the test, their layouts, and the queries about them. */
#include "model.h"
#include "sym_rt.h"

Model *models[128];
uint32_t model_count;
static Dcl this_module = {.kind = DCL_MODULE}, foreign_module = {.kind = DCL_MODULE};
static Dcl proto_p = {.kind = DCL_PROTOCOL}, proto_q = {.kind = DCL_PROTOCOL, .flags = DCL_F_CLASS_BOUND};
static Dcl proto_error = {.kind = DCL_PROTOCOL};
static const Dcl *const only_p[] = {&proto_p}, *const only_q[] = {&proto_q}, *const only_error[] = {&proto_error};
const Conf conf_p = {.proto = &proto_p}, conf_q = {.proto = &proto_q}, conf_error = {.proto = &proto_error};

static const Model *of(const Ty *t) { return (const Model *)(const void *)t; }

const Ty *model(const char *name) {
    for (uint32_t i = 0; i < model_count; i++) if (!strcmp(models[i]->name, name)) return &models[i]->ty;
    fprintf(stderr, "no type %s\n", name);
    abort();
}
const Dcl *model_case(const Ty *t, uint32_t i) { return of(t)->case_list.items[i]; }
const Dcl *model_field(const Ty *t, uint32_t i) { return of(t)->fields.items[i]; }

enum { TRIVIAL = 1, ONE_REF = 2, MEMORY = 4, PINNED = 8, UNSIZED = 16 };

static Model *add(OneCx *cx, const char *name, TyKind kind, uint32_t size, uint32_t align, int how) {
    Model *m = ONE_NEW(cx->arena, Model);
    m->name = name;
    m->ty.kind = kind;
    m->ty.id = m->slot = model_count;
    m->info = (TlInfo){
        .is = {.known = true, .trivial = how & TRIVIAL, .single_ref = (how & ONE_REF) != 0,
               .address_only = (how & MEMORY) != 0, .copyable = true},
        .fixed = !(how & UNSIZED), .takable = !(how & (PINNED | UNSIZED)), .size = size, .align = align,
        .stride = (size + align - 1) / align * align,
    };
    models[model_count++] = m;
    return m;
}

static Model *nominal(OneCx *cx, const char *name, DclKind kind, uint32_t size, uint32_t align, int how) {
    Model *m = add(cx, name, TY_NOMINAL, size, align, how);
    Dcl *d = ONE_NEW(cx->arena, Dcl);
    *d = (Dcl){.kind = kind, .parent = &this_module};
    m->decl = m->ty.as.nominal.decl = d;
    return m;
}

static DclList members(OneCx *cx, DclKind kind, const Dcl *parent, uint32_t count) {
    const Dcl **items = ONE_NEW_N(cx->arena, const Dcl *, count);
    for (uint32_t i = 0; i < count; i++) {
        Dcl *d = ONE_NEW(cx->arena, Dcl);
        *d = (Dcl){.kind = kind, .parent = parent, .sub = i};
        items[i] = d;
    }
    return (DclList){items, count};
}

static void part(Model *m, const char *type, uint32_t offset) {
    m->parts[m->part_count] = model(type);
    m->offsets[m->part_count++] = offset;
}
static void structure(OneCx *cx, Model *m) { m->fields = members(cx, DCL_VAR, m->decl, m->part_count); }

static void add_case(OneCx *cx, Model *m, const char *payload, uint32_t tag, TlBits a, TlBits b) {
    TlBits *bits = ONE_NEW_N(cx->arena, TlBits, 2);
    TlCase *c = &m->cases[m->case_count++];
    bits[0] = a;
    bits[1] = b;
    *c = (TlCase){.payload = payload ? model(payload) : NULL, .tag = tag, .bits = bits, .bit_count = !a.size ? 0u : !b.size ? 1u : 2u};
}
static void enumeration(OneCx *cx, Model *m) {
    m->case_list = members(cx, DCL_CASE, m->decl, m->case_count);
    for (uint32_t i = 0; i < m->case_count; i++) m->cases[i].decl = m->case_list.items[i];
}

#define BITS(...) ((TlBits){__VA_ARGS__})
#define NO_BITS ((TlBits){0, 0, 0, 0})
#define ALL UINT64_MAX
#define TOP (UINT64_C(3) << 62)
#define TOP_IS(n) ((uint64_t)(n) << 62)

static void add_optional(OneCx *cx, const char *name, const char *of_type, int how, TlBits none) {
    const Model *w = of(model(of_type));
    Model *m = nominal(cx, name, DCL_ENUM, w->info.size, w->info.align, how);
    m->wrapped = &w->ty;
    add_case(cx, m, of_type, 0, NO_BITS, NO_BITS);
    add_case(cx, m, NULL, 1, none, NO_BITS);
    enumeration(cx, m);
}

static void add_exist(OneCx *cx, const char *name, uint32_t size, int how, const Dcl *const *protos, bool any_object) {
    Model *m = add(cx, name, TY_EXIST, size, 8, how);
    m->ty.as.exist.protos = protos;
    m->ty.as.exist.proto_count = protos ? 1 : 0;
    m->ty.as.exist.any_object = any_object;
}

static void add_storage(OneCx *cx, const char *name, TyRefKind kind, const char *type, int how) {
    Model *m = add(cx, name, TY_REF, 8, 8, how);
    m->ty.as.ref.kind = kind;
    m->ty.as.ref.type = model(type);
}

static void add_metatype(OneCx *cx, const char *name, TyKind kind, uint32_t size, TyMetaRep rep, const char *inner) {
    Model *m = add(cx, name, kind, size, 8, TRIVIAL);
    m->ty.meta = rep;
    m->ty.as.inner = model(inner);
}

static void add_opened(OneCx *cx, const char *name, const char *exist, int how) {
    Model *m = add(cx, name, TY_OPENED, 8, 8, how);
    m->ty.as.opened.exist = model(exist);
    m->ty.flags = TY_HAS_OPENED;
}

static void add_enums(OneCx *cx) {
    Model *m = nominal(cx, "Plain", DCL_ENUM, 1, 1, TRIVIAL);
    for (uint32_t i = 0; i < 5; i++) add_case(cx, m, NULL, i, BITS(0, 1, 0xFF, i), NO_BITS);
    enumeration(cx, m);

    add_optional(cx, "C?", "C", 0, BITS(0, 8, ALL, 0));
    add_optional(cx, "NSObject?", "NSObject", 0, BITS(0, 8, ALL, 0));
    add_optional(cx, "String?", "String", 0, BITS(8, 8, ALL, 0));
    add_optional(cx, "Block?", "Block", 0, BITS(0, 8, ALL, 0));
    add_optional(cx, "Q?", "Q", 0, BITS(0, 8, ALL, 0));

    m = nominal(cx, "Byte3", DCL_ENUM, 2, 1, TRIVIAL);
    add_case(cx, m, "UInt8", 0, BITS(1, 1, 0xFF, 0), NO_BITS);
    add_case(cx, m, NULL, 1, BITS(1, 1, 0xFF, 1), BITS(0, 1, 0xFF, 0));
    add_case(cx, m, NULL, 2, BITS(1, 1, 0xFF, 1), BITS(0, 1, 0xFF, 1));
    enumeration(cx, m);

    m = nominal(cx, "Spare", DCL_ENUM, 8, 8, 0);
    add_case(cx, m, "C", 0, BITS(0, 8, TOP, 0), NO_BITS);
    add_case(cx, m, "D", 1, BITS(0, 8, TOP, TOP_IS(1)), NO_BITS);
    add_case(cx, m, NULL, 2, BITS(0, 8, ALL, TOP_IS(2)), NO_BITS);
    add_case(cx, m, NULL, 3, BITS(0, 8, ALL, TOP_IS(2) | 8), NO_BITS);
    enumeration(cx, m);

    m = nominal(cx, "Tagged", DCL_ENUM, 17, 8, 0);
    add_case(cx, m, "String", 0, BITS(16, 1, 0xFF, 0), NO_BITS);
    add_case(cx, m, "UInt8", 1, BITS(16, 1, 0xFF, 1), NO_BITS);
    add_case(cx, m, NULL, 3, BITS(16, 1, 0xFF, 3), BITS(0, 8, ALL, 0));
    add_case(cx, m, "S2", 2, BITS(16, 1, 0xFF, 2), NO_BITS);
    add_case(cx, m, NULL, 4, BITS(16, 1, 0xFF, 3), BITS(0, 8, ALL, 1));
    enumeration(cx, m);

    m = nominal(cx, "Nested", DCL_ENUM, 9, 8, 0);
    add_case(cx, m, "C?", 0, BITS(8, 1, 0xFF, 0), NO_BITS);
    add_case(cx, m, "C", 1, BITS(8, 1, 0xFF, 1), NO_BITS);
    add_case(cx, m, NULL, 2, BITS(8, 1, 0xFF, 2), BITS(0, 8, ALL, 0));
    enumeration(cx, m);

    /* The outer tag is in bits that the inner enum leaves free. */
    m = nominal(cx, "Deep", DCL_ENUM, 8, 8, 0);
    add_case(cx, m, "Spare", 0, BITS(0, 8, TOP >> 2, 0), NO_BITS);
    add_case(cx, m, "C", 1, BITS(0, 8, TOP >> 2, TOP_IS(1) >> 2), NO_BITS);
    add_case(cx, m, NULL, 2, BITS(0, 8, ALL, TOP_IS(2) >> 2), NO_BITS);
    enumeration(cx, m);
    add_optional(cx, "Spare?", "Spare", 0, BITS(0, 8, ALL, UINT64_C(0xF000000000000007)));

    /* A payload without bytes counts as none, wherever its case stands. */
    m = nominal(cx, "Unit", DCL_ENUM, 8, 8, 0);
    add_case(cx, m, NULL, 1, BITS(0, 8, ALL, 0), NO_BITS);
    add_case(cx, m, "C", 0, NO_BITS, NO_BITS);
    add_case(cx, m, "()", 2, BITS(0, 8, ALL, 1), NO_BITS);
    enumeration(cx, m);

    m = nominal(cx, "Tree", DCL_ENUM, 8, 8, 0);
    add_case(cx, m, "NativeObject", 0, NO_BITS, NO_BITS);
    add_case(cx, m, NULL, 1, BITS(0, 8, ALL, 0), NO_BITS);
    enumeration(cx, m);

    m = nominal(cx, "T?", DCL_ENUM, 0, 1, MEMORY | UNSIZED);
    m->wrapped = model("T");
    m->dynamic = true;
    add_case(cx, m, "T", 0, NO_BITS, NO_BITS);
    add_case(cx, m, NULL, 1, NO_BITS, NO_BITS);
    enumeration(cx, m);
    m = nominal(cx, "Generic", DCL_ENUM, 0, 1, MEMORY | UNSIZED);
    m->dynamic = true;
    add_case(cx, m, NULL, 2, NO_BITS, NO_BITS);
    add_case(cx, m, "T", 0, NO_BITS, NO_BITS);
    add_case(cx, m, "String", 1, NO_BITS, NO_BITS);
    add_case(cx, m, NULL, 3, NO_BITS, NO_BITS);
    enumeration(cx, m);
}

void model_all(OneCx *cx) {
    static IrSig thick = {.rep = IR_REP_THICK}, block = {.rep = IR_REP_BLOCK};
    Model *m;
    nominal(cx, "Int", DCL_STRUCT, 8, 8, TRIVIAL);
    nominal(cx, "UInt8", DCL_STRUCT, 1, 1, TRIVIAL);
    add(cx, "()", TY_TUPLE, 0, 1, TRIVIAL);
    nominal(cx, "Int16", DCL_STRUCT, 2, 2, TRIVIAL);
    nominal(cx, "Int32", DCL_STRUCT, 4, 4, TRIVIAL);
    add(cx, "NativeObject", TY_BUILTIN, 8, 8, ONE_REF)->ty.as.builtin = sv_from_cstr("NativeObject");
    add(cx, "BridgeObject", TY_BUILTIN, 8, 8, 0)->ty.as.builtin = sv_from_cstr("BridgeObject");
    m = nominal(cx, "C", DCL_CLASS, 8, 8, ONE_REF);
    m->fields = members(cx, DCL_VAR, m->decl, 2);
    m->offsets[0] = 16;
    m->offsets[1] = 24;
    m = nominal(cx, "D", DCL_CLASS, 8, 8, ONE_REF);
    m->super = model("C");
    m = nominal(cx, "NSObject", DCL_CLASS, 8, 8, ONE_REF);
    ((Dcl *)(uintptr_t)m->decl)->parent = &foreign_module;
    m = nominal(cx, "N", DCL_CLASS, 8, 8, ONE_REF);
    m->super = model("NSObject");
    nominal(cx, "Tail", DCL_CLASS, 8, 8, ONE_REF);
    m = nominal(cx, "Actor", DCL_ACTOR, 8, 8, ONE_REF);
    ((Dcl *)(uintptr_t)m->decl)->flags = DCL_F_DEFAULT_ACTOR;
    add(cx, "Fn", TY_LFUNC, 16, 8, 0)->ty.as.lfunc = &thick;
    add(cx, "Block", TY_LFUNC, 8, 8, ONE_REF)->ty.as.lfunc = &block;
    add_exist(cx, "P", 40, MEMORY, only_p, false);
    add_exist(cx, "Any", 32, MEMORY, NULL, false);
    add_exist(cx, "AnyObject", 8, ONE_REF, NULL, true);
    add_exist(cx, "Q", 16, 0, only_q, true);
    add_exist(cx, "Error", 8, 0, only_error, false);
    add(cx, "T", TY_PARAM, 0, 1, MEMORY | UNSIZED);

    m = nominal(cx, "S1", DCL_STRUCT, 16, 8, TRIVIAL);
    part(m, "UInt8", 0); part(m, "Int32", 4); part(m, "Int", 8);
    structure(cx, m);
    m = nominal(cx, "String", DCL_STRUCT, 16, 8, 0);
    part(m, "Int", 0); part(m, "BridgeObject", 8);
    structure(cx, m);
    m = nominal(cx, "S2", DCL_STRUCT, 10, 8, 0);
    part(m, "C", 0); part(m, "Int16", 8);
    structure(cx, m);
    m = nominal(cx, "S3", DCL_STRUCT, 27, 8, 0);
    part(m, "String", 0); part(m, "S2", 16); part(m, "UInt8", 26);
    structure(cx, m);
    m = add(cx, "Pair", TY_TUPLE, 24, 8, 0);
    part(m, "UInt8", 0); part(m, "String", 8);
    m = nominal(cx, "Big", DCL_STRUCT, 32, 8, 0);
    part(m, "C", 0); part(m, "Int", 8); part(m, "Int", 16); part(m, "C", 24);
    structure(cx, m);
    add(cx, "DynamicPair", TY_TUPLE, 0, 1, MEMORY | UNSIZED);
    nominal(cx, "Vector", DCL_STRUCT, 16, 16, TRIVIAL);
    nominal(cx, "E1", DCL_STRUCT, 16, 8, TRIVIAL);
    add_enums(cx);

    m = nominal(cx, "HasWeak", DCL_STRUCT, 16, 8, MEMORY | PINNED);
    add_storage(cx, "weak C", TY_REF_WEAK, "C?", MEMORY | PINNED);
    add_storage(cx, "weak NSObject", TY_REF_WEAK, "NSObject?", MEMORY | PINNED);
    add_storage(cx, "unowned C", TY_REF_UNOWNED, "C", 0);
    add_storage(cx, "unowned NSObject", TY_REF_UNOWNED, "NSObject", MEMORY | PINNED);
    add_storage(cx, "unmanaged C", TY_REF_UNMANAGED, "C", TRIVIAL);
    add_storage(cx, "weak Q", TY_REF_WEAK, "Q?", MEMORY | PINNED);
    models[model_count - 1]->info.size = models[model_count - 1]->info.stride = 16;

    add(cx, "ImplicitActor", TY_BUILTIN, 16, 8, 0);
    add_metatype(cx, "C.Type", TY_METATYPE, 8, TY_META_THICK, "C");
    add_metatype(cx, "NSObject.Type", TY_METATYPE, 8, TY_META_THICK, "NSObject");
    add_metatype(cx, "T.Type", TY_METATYPE, 8, TY_META_THICK, "T");
    add_metatype(cx, "objc C.Type", TY_METATYPE, 8, TY_META_OBJC, "C");
    add_metatype(cx, "thin Int.Type", TY_METATYPE, 0, TY_META_THIN, "Int");
    add(cx, "Int1", TY_BUILTIN, 1, 1, TRIVIAL)->ty.as.builtin = sv_from_cstr("Int1");
    add_metatype(cx, "Any.Type", TY_EXIST_META, 8, TY_META_THICK, "Any");
    add_metatype(cx, "P.Type", TY_EXIST_META, 16, TY_META_THICK, "P");
    add_metatype(cx, "Q.Type", TY_EXIST_META, 16, TY_META_THICK, "Q");
    add_metatype(cx, "Error.Type", TY_EXIST_META, 16, TY_META_THICK, "Error");
    add_opened(cx, "opened P", "P", MEMORY | UNSIZED);
    add_opened(cx, "opened Q", "Q", ONE_REF);
    add_opened(cx, "opened Error", "Error", MEMORY | UNSIZED);
    add_metatype(cx, "opened P.Type", TY_METATYPE, 8, TY_META_THICK, "opened P");
}

/* ---- Queries ---- */

const TlInfo *tl_info(OneCx *cx, const Ty *t, const GenSig *sig) { (void)cx; (void)sig; return &of(t)->info; }
TlClass tl_class(OneCx *cx, const Ty *t, const GenSig *sig) { (void)cx; (void)sig; return of(t)->info.is; }
const Ty *tl_layout_type(OneCx *cx, const Ty *t) { (void)cx; return t; }
const Ty *tl_lower(OneCx *cx, const Ty *t, TlPattern p) { (void)cx; (void)p; return t; }
bool tl_parts(OneCx *cx, const Ty *t, const GenSig *in, const Ty *const **types, uint32_t *count) {
    (void)cx; (void)in;
    *types = of(t)->parts;
    *count = of(t)->part_count;
    return true;
}
bool tl_field_offset(OneCx *cx, const Ty *t, const Dcl *field, uint32_t index, const GenSig *in, uint32_t *offset) {
    (void)cx; (void)in;
    *offset = of(t)->offsets[field ? field->sub : index];
    return of(t)->info.fixed;
}
const TlEnum *tl_enum(OneCx *cx, const Ty *t, const GenSig *in) {
    (void)in;
    if (of(t)->dynamic) return NULL;
    TlEnum *en = ONE_NEW(cx->arena, TlEnum);
    *en = (TlEnum){.cases = of(t)->cases, .case_count = of(t)->case_count};
    return en;
}
const Ty *ty_builtin(OneCx *cx, const char *name) { (void)cx; return model(name); }
const Ty *ty_wrapped(OneCx *cx, const Ty *t) { (void)cx; return of(t)->wrapped; }
const Ty *ty_superclass(OneCx *cx, const Ty *t, const GenSig *sig) { (void)cx; (void)sig; return of(t)->super; }
const Dcl *ty_decl(const Ty *t) { return ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL; }
bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out) {
    (void)cx;
    for (uint32_t i = 0; i < model_count; i++) if (models[i]->decl == type) *out = models[i]->fields;
    return true;
}
bool dcl_cases(OneCx *cx, const Dcl *type, DclList *out) {
    (void)cx;
    for (uint32_t i = 0; i < model_count; i++) if (models[i]->decl == type) *out = models[i]->case_list;
    return true;
}
bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) { (void)cx; (void)d; *out = NULL; return true; }
const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d) { (void)cx; (void)d; return NULL; }
/* This model loads class metadata from the table in the test frame. */
const RtDecl *sym_rt_decl(OneCx *cx, const Dcl *d) { (void)cx; (void)d; return NULL; }
DclReach dcl_reach(OneCx *cx, const Dcl *d) { (void)cx; return d->parent == &foreign_module ? DCL_OBJC : DCL_HERE; }
const Dcl *dcl_this_module(OneCx *cx) { (void)cx; return &this_module; }
const Dcl *dcl_module_of(const Dcl *d) { return d->parent; }
const Ty *dcl_self_type(OneCx *cx, const Dcl *d) {
    (void)cx;
    for (uint32_t i = 0; i < model_count; i++) if (models[i]->decl == d) return &models[i]->ty;
    return NULL;
}
bool dcl_params(OneCx *cx, const Dcl *c, const DclParam **out, uint32_t *count) {
    static const DclParam one;
    *out = &one;
    *count = of(dcl_self_type(cx, c->parent))->cases[c->sub].payload != NULL;
    return true;
}
const Ty *ty_of_member(OneCx *cx, const Ty *base, const Dcl *d, const GenSig *in) {
    (void)cx; (void)in;
    return of(base)->cases[d->sub].payload;
}
