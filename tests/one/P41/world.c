#include "world.h"

#include "rq.h"
#include "sym.h"
#include "tl.h"

#include <string.h>

typedef struct Named {                   /* a struct */
    Dcl decl, field;
    const Dcl *fields[1];
    const Ty *part;
    uint32_t size, align;
} Named;

static const ChHeaders *headers;
static Dcl optional = {.kind = DCL_ENUM};
static ONE_VEC(Named *) structs;

void world_open(OneCx *cx, const ChHeaders *h) {
    imp_use(cx, h);
    headers = h;
    optional.name = sv_from_cstr("Optional");
    structs.items = NULL;
    structs.count = structs.cap = 0;
}

const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    (void)cx;
    return which == DCL_K_OPTIONAL ? &optional : NULL;
}

bool dcl_primary(OneCx *cx, const Dcl *proto, DclList *out) {
    (void)cx;
    (void)proto;
    *out = (DclList){0};
    return true;
}

/* ---- C types in Swift ---- */

static const Ty *struct_ty(OneCx *cx, const Ty *part, uint64_t size, uint32_t align) {
    for (uint32_t i = 0; i < structs.count; i++) {
        const Named *n = structs.items[i];
        if (n->part == part && n->size == size && n->align == align) return ty_nominal(cx, &n->decl, NULL, 0);
    }
    Named *n = ONE_NEW(cx->module->arena, Named);
    *n = (Named){.part = part, .size = (uint32_t)size, .align = align};
    n->decl.kind = DCL_STRUCT;
    n->decl.id = 1000000 + structs.count;
    n->decl.name = sv_from_cstr(one_printf(cx->module->arena, "S%u", structs.count));
    n->field = (Dcl){.kind = DCL_VAR, .name = sv_from_cstr("value"), .parent = &n->decl, .id = 2000000 + structs.count};
    n->fields[0] = &n->field;
    *ONE_PUSH(cx->module->arena, &structs) = n;
    return ty_nominal(cx, &n->decl, NULL, 0);
}

static const Ty *swift_type(OneCx *cx, const CbType *t) {
    static const char *const ints[] = {"Int8", "Int16", "Int32", "Int64"};
    uint32_t size = (uint32_t)t->size, log = size == 8 ? 3 : size == 4 ? 2 : size == 2 ? 1 : 0;
    switch (t->kind) {
    case CB_T_BOOL: return struct_ty(cx, ty_builtin(cx, "Int1"), 1, 1);
    case CB_T_INT: return struct_ty(cx, ty_builtin(cx, ints[log]), size, size);
    case CB_T_FLOAT:
        if (size == 2) return struct_ty(cx, ty_builtin(cx, "FPIEEE16"), 2, 2);
        if (size == 4) return struct_ty(cx, ty_builtin(cx, "FPIEEE32"), 4, 4);
        return struct_ty(cx, struct_ty(cx, ty_builtin(cx, "FPIEEE64"), 8, 8), 8, 8);
    case CB_T_POINTER: return ty_optional(cx, ty_builtin(cx, "RawPointer"));
    case CB_T_OBJECT: return ty_optional(cx, ty_exist(cx, NULL, 0, NULL, true, NULL, 0));
    case CB_T_RECORD: case CB_T_VECTOR: return struct_ty(cx, NULL, t->size, t->align);
    default: return NULL;
    }
}

/* A pointer that cannot be nil is a struct, a C enum an enum with the bits of its number. Headers decide that type by type;
 * here it is drawn from the name of the function, so that each way is met in many bodies. */
static const Ty *swift_param(OneCx *cx, const CbType *t, const Dcl *func) {
    uint32_t draw = func ? (uint32_t)(sv_hash(func->name) >> 3) : 0;
    if (t->kind == CB_T_POINTER && (draw & 1)) return struct_ty(cx, ty_builtin(cx, "RawPointer"), 8, 8);
    if (t->kind == CB_T_INT && (draw & 6) == 6) return struct_ty(cx, NULL, t->size, t->align);
    return swift_type(cx, t);
}

const CbType *world_func_type(OneCx *cx, const Dcl *func, const StrView **names) {
    CbParser parser, *p = &parser;
    CbText text;
    CbSpec spec;
    CbDeclarator d;
    cb_parser_init(p, cx, func);
    if (!dcl_c_text(cx, func, sv_empty(), CB_ORDINARY, &text) || !cb_tokens(p, text.text, &p->toks)) return NULL;
    p->pack = text.pack;
    if (!cb_specifiers(p, &spec) || !cb_declarator(p, &spec, &d) || d.type->kind != CB_T_FUNC) return NULL;
    if (!cb_complete(p, d.type->of)) return NULL;
    for (uint32_t i = 0; i < d.type->param_count; i++) if (!cb_complete(p, d.type->params[i])) return NULL;
    if (names) *names = d.param_names;
    return d.type;
}

static bool contains(StrView s, const char *part) {
    size_t n = strlen(part);
    for (uint32_t i = 0; i + n <= s.len; i++) if (memcmp(s.ptr + i, part, n) == 0) return true;
    return false;
}

/* A function whose name begins with cf_ takes and gives CF objects: pointers to C, counted by Swift. One whose name
 * contains `eats` releases its objects, one with `make` or `create` gives a new one. */
const IrSig *tl_sig_of(OneCx *cx, TlFuncRef f) {
    const CbType *t = world_func_type(cx, f.decl, NULL);
    if (!t || t->variadic) return NULL;
    bool cf = sv_starts_with_cstr(f.decl->name, "cf_"), eats = contains(f.decl->name, "eats");
    const Ty *object = ty_optional(cx, ty_exist(cx, NULL, 0, NULL, true, NULL, 0));
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, t->param_count + 1), result = {0};
    for (uint32_t i = 0; i < t->param_count; i++) {
        const CbType *p = t->params[i];
        bool counted = p->kind == CB_T_OBJECT || (cf && p->kind == CB_T_POINTER);
        params[i] = (IrSlotTy){.ty = counted ? object : swift_param(cx, p, f.decl), .conv = !counted ? IR_IN_TRIVIAL : eats ? IR_IN_OWNED : IR_IN_GUARANTEED};
        if (!params[i].ty) return NULL;
    }
    if (t->of->kind != CB_T_VOID) {
        bool counted = t->of->kind == CB_T_OBJECT || (cf && t->of->kind == CB_T_POINTER);
        bool owned = contains(f.decl->name, "create") || contains(f.decl->name, "make");
        result = (IrSlotTy){.ty = counted ? object : swift_param(cx, t->of, f.decl),
                            .conv = !counted ? IR_OUT_TRIVIAL : owned ? IR_OUT_OWNED : IR_OUT_AUTORELEASED};
        if (!result.ty) return NULL;
    }
    return ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = params, .param_count = t->param_count, .results = &result,
                               .result_count = t->of->kind != CB_T_VOID});
}

/* ---- Types ---- */

static bool is_optional(const Ty *t) { return ty_is(t, TY_NOMINAL) && t->as.nominal.decl == &optional; }
static const Named *named(const Ty *t) {
    if (!ty_is(t, TY_NOMINAL) || t->as.nominal.decl->kind != DCL_STRUCT) return NULL;
    return (const Named *)(const void *)t->as.nominal.decl;
}

TlClass tl_class(OneCx *cx, const Ty *t, const GenSig *sig) {
    TlClass c = {.known = true, .trivial = true, .copyable = true};
    if (is_optional(t)) return tl_class(cx, t->as.nominal.args[0], sig);
    if (ty_is(t, TY_EXIST)) { c.trivial = false; c.single_ref = true; }
    return c;
}

static void size_of(const Ty *t, uint32_t *size, uint32_t *align) {
    static const struct { const char *name; uint32_t size; } sizes[] = {
        {"Int1", 1}, {"Int8", 1}, {"Int16", 2}, {"Int32", 4}, {"FPIEEE16", 2}, {"FPIEEE32", 4}, {"Int128", 16},
    };
    *size = 8;
    if (ty_is(t, TY_BUILTIN))
        for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++)
            if (sv_eq_cstr(t->as.builtin, sizes[i].name)) *size = sizes[i].size;
    *align = *size;
    if (named(t)) { *size = named(t)->size; *align = named(t)->align; }
    if (!ty_is(t, TY_TUPLE)) return;
    uint32_t end = 0, most = 1;
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        uint32_t s, a;
        size_of(t->as.tuple.elems[i].type, &s, &a);
        end = (end + a - 1) / a * a + s;
        if (a > most) most = a;
    }
    *size = end;
    *align = most;
}

const TlInfo *tl_info(OneCx *cx, const Ty *t, const GenSig *sig) {
    static TlInfo ring[8];               /* the last ones asked for */
    static uint32_t next;
    TlInfo *i = &ring[next++ % 8];
    *i = (TlInfo){.is = tl_class(cx, t, sig), .fixed = true, .takable = true};
    size_of(t, &i->size, &i->align);
    i->stride = i->size ? (i->size + i->align - 1) / i->align * i->align : 1;
    return i;
}

bool tl_parts(OneCx *cx, const Ty *t, const GenSig *in, const Ty *const **types, uint32_t *count) {
    (void)cx;
    (void)in;
    *count = 0;
    *types = NULL;
    if (!named(t)) return true;
    if (!named(t)->part) return false;
    *types = &named(t)->part;
    *count = 1;
    return true;
}

const Ty *tl_lower(OneCx *cx, const Ty *type, TlPattern pattern) {
    (void)cx;
    (void)pattern;
    return type;
}

/* ---- Declarations and symbols ---- */

DclReach dcl_reach(OneCx *cx, const Dcl *d) {
    (void)cx;
    const ChDecl *found = ch_find(headers, d->name, false);
    return found && found->is_body ? DCL_INLINE_C : DCL_C;
}

bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out) {
    const Named *n = (const Named *)(const void *)type;
    (void)cx;
    *out = (DclList){.items = n->fields, .count = 1};
    return type->kind == DCL_STRUCT && n->part;
}

const char *dcl_full_name(OneCx *cx, const Dcl *d) { return one_printf(cx->module->arena, "%.*s", (int)d->name.len, d->name.ptr); }

bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {     /* no struct of a C type is generic */
    (void)cx;
    (void)d;
    *out = NULL;
    return true;
}

/* The only members here are the one field of each struct. */
bool dcl_storage(OneCx *cx, const Dcl *var, DclStorage *out) {
    (void)cx;
    *out = (DclStorage){.stored = true, .direct_here = true};
    return var->kind == DCL_VAR && var->parent;
}

const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    return d->parent;
}

const Ty *dcl_type(OneCx *cx, const Dcl *d) {
    if (d->parent) return ((const Named *)(const void *)d->parent)->part;
    CbParser parser, *p = &parser;
    cb_parser_init(p, cx, d);
    const CbBind *b = cb_find(p, d->name, false);
    return b && b->kind == CB_BIND_GLOBAL && cb_complete(p, b->type) ? swift_type(cx, b->type) : NULL;
}

const char *sym_foreign(OneCx *cx, const Dcl *func) {
    return one_printf(cx->module->arena, "%.*s", (int)func->name.len, func->name.ptr);
}
bool sym_link(OneCx *cx, TlFuncRef f, SymLink *out) {
    (void)cx;
    (void)f;
    *out = (SymLink){.linkage = IR_EXTERNAL};
    return true;
}
bool sym_link_data(OneCx *cx, const Dcl *d, const DclConf *conf, SymLink *out) {
    (void)cx;
    (void)d;
    (void)conf;
    *out = (SymLink){.linkage = IR_EXTERNAL};
    return true;
}
