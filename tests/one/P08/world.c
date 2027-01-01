/*
 * world.c: the declarations of world.h, and what dcl.h and tl.h say about them.
 */
#include "world.h"
#include "dcl_image.h"
#include "dcl_sendable.h"
#include "tl.h"

#include <stdarg.h>

typedef struct Fake {
    Dcl d;
    const Ty *type, *super;
    const Dcl **members;
    uint32_t member_count, member_cap;
    DclStorage storage;
} Fake;

static World *the_world;
static Fake **fakes;
static uint32_t fake_count, fake_cap;

void dcl_close_images(OneModule *module) { (void)module; }

static Fake *fake(const Dcl *d) { return d ? fakes[d->id] : NULL; }

static void *longer(void *items, uint32_t count, uint32_t *cap, size_t size) {
    if (count < *cap) return items;
    *cap = *cap ? *cap * 2 : 8;
    items = realloc(items, *cap * size);
    if (!items) abort();
    return items;
}

static const Dcl *add(DclKind kind, const char *name, const Dcl *parent, uint32_t flags, const Ty *type) {
    Fake *f = calloc(1, sizeof *f);
    f->d = (Dcl){.kind = kind, .name = sv_from_cstr(name), .parent = parent, .flags = flags, .file = 0, .id = fake_count};
    f->type = type;
    f->storage = (DclStorage){.stored = true, .settable = true};
    fakes = longer(fakes, fake_count, &fake_cap, sizeof *fakes);
    fakes[fake_count++] = f;
    Fake *up = fake(parent);
    if (!up || kind == DCL_ACCESSOR || up->d.kind == DCL_MODULE) return &f->d;
    up->members = longer(up->members, up->member_count, &up->member_cap, sizeof *up->members);
    up->members[up->member_count++] = &f->d;
    return &f->d;
}

/* ---- dcl.h ---- */

const Dcl *dcl_this_module(OneCx *cx) { (void)cx; return the_world->module; }
const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    for (d = d ? d->parent : NULL; d && !dcl_is_type(d); d = d->parent) {}
    return d;
}
const Dcl *dcl_module_of(const Dcl *d) { while (d->parent) d = d->parent; return d; }
const char *dcl_full_name(OneCx *cx, const Dcl *d) {
    const char *mine = one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr);
    return d->parent ? one_printf(cx->arena, "%s.%s", dcl_full_name(cx, d->parent), mine) : mine;
}
bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) { (void)cx; (void)d; *out = NULL; return true; }
const Ty *dcl_type(OneCx *cx, const Dcl *d) { return fake(d)->type ? fake(d)->type : ty_unknown(cx); }
bool dcl_superclass(OneCx *cx, const Dcl *cls, const Ty **out) { (void)cx; *out = fake(cls)->super; return true; }
bool dcl_storage(OneCx *cx, const Dcl *d, DclStorage *out) { (void)cx; *out = fake(d)->storage; return true; }
DclIso dcl_isolation(OneCx *cx, const Dcl *d) {
    (void)cx;
    return (DclIso){.kind = d->parent && d->parent->kind == DCL_ACTOR ? DCL_ISO_SELF : DCL_ISO_NONE};
}
/* Classes are not, numbers are. */
DclSendable dcl_sendable(OneCx *cx, const Ty *t, const GenSig *sig) {
    (void)cx; (void)sig;
    return (DclSendable){ty_is(t, TY_NOMINAL) ? TY_NO : TY_YES, t};
}
const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    (void)cx;
    return !the_world ? NULL : which == DCL_K_OPTIONAL ? the_world->optional : which == DCL_K_ERROR ? the_world->proto : NULL;
}
static bool list(OneCx *cx, const Dcl *type, DclKind kind, DclList *out) {
    const Fake *f = fake(type);
    const Dcl **items = ONE_NEW_N(cx->arena, const Dcl *, f->member_count + 1);
    *out = (DclList){items, 0};
    for (uint32_t n = 0; n < f->member_count; n++)
        if (f->members[n]->kind == kind && f != fake(f->members[n]) && fake(f->members[n])->storage.stored) items[out->count++] = f->members[n];
    return true;
}
bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count) {
    const TyFunc *f = &dcl_type(cx, d)->as.func;
    DclParam *all = ONE_NEW_N(cx->arena, DclParam, f->param_count + 1);
    for (uint32_t n = 0; n < f->param_count; n++) all[n].type = f->params[n].type;
    *out = all;
    *count = f->param_count;
    return true;
}

/* The protocols here ask for nothing and have no members. */
bool dcl_proto_family(OneCx *cx, const Dcl *proto, DclList *out, bool *class_bound) {
    const Dcl **one = ONE_NEW(cx->arena, const Dcl *);
    *one = proto;
    *out = (DclList){one, 1};
    *class_bound = false;
    return true;
}
bool dcl_proto_reqs(OneCx *cx, const Dcl *proto, const GenReq **out, uint32_t *count) { (void)cx; (void)proto; *out = NULL; *count = 0; return true; }
bool dcl_members(OneCx *cx, const Dcl *type, DclList *out) { (void)cx; *out = (DclList){NULL, 0}; return type->kind == DCL_PROTOCOL; }
bool dcl_primary(OneCx *cx, const Dcl *proto, DclList *out) { (void)cx; (void)proto; (void)out; return false; }
bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out) { return list(cx, type, DCL_VAR, out); }
bool dcl_cases(OneCx *cx, const Dcl *type, DclList *out) { return list(cx, type, DCL_CASE, out); }

/* ---- tl.h ---- */

static TlClass whole(OneCx *cx, const Ty *const *parts, uint32_t count) {
    TlClass c = {.known = true, .trivial = true, .copyable = true};
    for (uint32_t n = 0; n < count; n++) {
        TlClass p = tl_class(cx, parts[n], NULL);
        c.known &= p.known;
        c.trivial &= p.trivial;
        c.address_only |= p.address_only;
    }
    return c;
}

static TlClass class_of_decl(OneCx *cx, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return (TlClass){.known = true, .single_ref = true, .copyable = true};
    const Fake *f = fake(d);
    const Ty **parts = ONE_NEW_N(cx->arena, const Ty *, f->member_count + 1);
    uint32_t count = 0;
    for (uint32_t n = 0; n < f->member_count; n++) {
        const Dcl *m = f->members[n];
        const Ty *type = fake(m)->type;
        if (m->kind == DCL_CASE && type->as.func.param_count) parts[count++] = ty_of_member(cx, t, m, NULL);
        if (m->kind == DCL_VAR && fake(m)->storage.stored) parts[count++] = fake(m)->storage.is_ref ? ty_ref(cx, fake(m)->storage.ref, type) : type;
    }
    TlClass c = whole(cx, parts, count);
    c.copyable = t != the_world->Lone;
    return c;
}

TlClass tl_class(OneCx *cx, const Ty *t, const GenSig *sig) {
    (void)sig;
    TlClass trivial = {.known = true, .trivial = true, .copyable = true}, managed = {.known = true, .copyable = true};
    switch (t->kind) {
    case TY_BUILTIN:
        managed.single_ref = true;
        return sv_eq_cstr(t->as.builtin, "NativeObject") ? managed : trivial;
    case TY_NOMINAL: return class_of_decl(cx, t);
    case TY_LFUNC: return t->as.lfunc->rep == IR_REP_THICK && !t->as.lfunc->noescape ? managed : trivial;
    case TY_METATYPE: case TY_EXIST_META: return trivial;
    case TY_TUPLE: {
        const Ty **parts = ONE_NEW_N(cx->arena, const Ty *, t->as.tuple.count + 1);
        for (uint32_t n = 0; n < t->as.tuple.count; n++) parts[n] = t->as.tuple.elems[n].type;
        return whole(cx, parts, t->as.tuple.count);
    }
    case TY_REF: return (TlClass){.known = true, .address_only = t->as.ref.kind == TY_REF_WEAK, .copyable = true};
    case TY_EXIST: case TY_OPENED:
        managed.address_only = t != the_world->Error;
        managed.single_ref = t == the_world->Error;
        return managed;
    default: return (TlClass){0};
    }
}
bool tl_parts(OneCx *cx, const Ty *t, const GenSig *in, const Ty *const **types, uint32_t *count) {
    (void)in;
    DclList fields;
    if (!ty_decl(t) || !dcl_fields(cx, ty_decl(t), &fields)) return false;
    const Ty **out = ONE_NEW_N(cx->arena, const Ty *, fields.count + 1);
    for (uint32_t n = 0; n < fields.count; n++) out[n] = fake(fields.items[n])->type;
    *types = out;
    *count = fields.count;
    return true;
}
TlPattern tl_of_decl(OneCx *cx, const Dcl *d) { (void)cx; (void)d; return tl_exact(); }
const Ty *tl_lower(OneCx *cx, const Ty *t, TlPattern p) {
    (void)p;
    return (t->kind == TY_METATYPE || t->kind == TY_EXIST_META) && t->meta == TY_META_NONE ? ty_metatype_as(cx, t, TY_META_THICK) : t;
}

/* ---- Making them ---- */

static const Dcl *field(const Dcl *type, const char *name, const Ty *ty, bool let) { return add(DCL_VAR, name, type, let ? DCL_F_LET : 0, ty); }

static const Ty *pair_type(OneCx *cx, const Ty *a, const Ty *b) { return ty_tuple(cx, (TyElem[]){{.type = a}, {.type = b}}, 2); }

static const Dcl *a_case(World *w, const Dcl *e, const char *name, const Ty *payload, const Ty *self) {
    TyParam p = {.type = payload};
    return add(DCL_CASE, name, e, 0, ty_func(w->cx, &(TyFunc){.params = &p, .param_count = payload != NULL, .result = self, .escaping = true}));
}

static void add_enums(World *w) {
    w->choice = add(DCL_ENUM, "Choice", w->module, 0, NULL);
    w->Choice = ty_nominal(w->cx, w->choice, NULL, 0);
    w->case_none = a_case(w, w->choice, "none", NULL, w->Choice);
    w->case_one = a_case(w, w->choice, "one", w->Obj, w->Choice);
    w->case_num = a_case(w, w->choice, "num", w->Int64, w->Choice);
    w->optional = add(DCL_ENUM, "Optional", w->swift, DCL_F_FROZEN, NULL);
    w->OptObj = ty_nominal(w->cx, w->optional, &w->Obj, 1);
    w->some = a_case(w, w->optional, "some", w->Obj, w->OptObj);
    w->nothing = a_case(w, w->optional, "none", NULL, w->OptObj);
}

static void four_fields(const World *w, const Dcl *type, const Dcl **out) {
    out[0] = field(type, "a", w->Obj, false);
    out[1] = field(type, "b", w->Obj, true);
    out[2] = field(type, "n", w->Int64, false);
    out[3] = field(type, "t", w->Tuple, false);
}

static const Dcl *an_init(World *w, const Dcl *type) {
    return add(DCL_INIT, "init", type, 0, ty_func(w->cx, &(TyFunc){.result = ty_nominal(w->cx, type, NULL, 0), .escaping = true}));
}

static void add_classes(World *w) {
    w->root = add(DCL_CLASS, "Root", w->module, 0, NULL);
    four_fields(w, w->root, w->root_fields);
    w->Root = ty_nominal(w->cx, w->root, NULL, 0);
    w->derived = add(DCL_CLASS, "Derived", w->module, 0, NULL);
    w->derived_fields[0] = field(w->derived, "c", w->Obj, false);
    w->derived_fields[1] = field(w->derived, "d", w->Obj, false);
    fake(w->derived)->super = w->Root;
    w->Derived = ty_nominal(w->cx, w->derived, NULL, 0);
    w->act = add(DCL_ACTOR, "Act", w->module, 0, NULL);
    w->act_e = field(w->act, "e", w->Obj, false);
    w->Act = ty_nominal(w->cx, w->act, NULL, 0);
    w->root_init = an_init(w, w->root);
    w->derived_init = an_init(w, w->derived);
    w->act_init = an_init(w, w->act);
}

static void add_structs(World *w) {
    w->pair = add(DCL_STRUCT, "Pair", w->module, 0, NULL);
    w->pair_x = field(w->pair, "x", w->Obj, false);
    w->pair_y = field(w->pair, "y", w->Obj, false);
    w->Pair = ty_nominal(w->cx, w->pair, NULL, 0);
    w->trio = add(DCL_STRUCT, "Trio", w->module, 0, NULL);
    four_fields(w, w->trio, w->trio_fields);
    w->Trio = ty_nominal(w->cx, w->trio, NULL, 0);
    w->trio_init = an_init(w, w->trio);
    w->acc = add(DCL_STRUCT, "Acc", w->module, 0, NULL);
    w->acc_fields[0] = field(w->acc, "p", w->Obj, false);
    w->acc_fields[1] = field(w->acc, "q", w->Obj, false);
    w->acc_fields[2] = field(w->acc, "r", w->Obj, false);
    w->acc_w = field(w->acc, "w", w->Obj, false);
    fake(w->acc_w)->storage = (DclStorage){.settable = true, .initializes = {w->acc_fields, 2}, .accesses = {w->acc_fields + 2, 1}};
    w->Acc = ty_nominal(w->cx, w->acc, NULL, 0);
    w->holder = add(DCL_STRUCT, "Weak", w->module, 0, NULL);
    w->holder_w = field(w->holder, "w", w->OptObj, false);
    fake(w->holder_w)->storage.is_ref = true;
    fake(w->holder_w)->storage.ref = TY_REF_WEAK;
    w->Holder = ty_nominal(w->cx, w->holder, NULL, 0);
    const Dcl *lone = add(DCL_STRUCT, "Lone", w->module, 0, NULL);
    field(lone, "o", w->Obj, false);
    w->Lone = ty_nominal(w->cx, lone, NULL, 0);
}

World *world_new(void) {
    World *w = calloc(1, sizeof *w);
    the_world = w;
    w->cx = one_test_cx("M");
    w->module = add(DCL_MODULE, "M", NULL, 0, NULL);
    w->swift = add(DCL_MODULE, "Swift", NULL, 0, NULL);
    w->Int64 = ty_builtin(w->cx, "Int64");
    w->Int1 = ty_builtin(w->cx, "Int1");
    w->Word = ty_builtin(w->cx, "Word");
    w->Box = ty_builtin(w->cx, "NativeObject");
    w->Pointer = ty_builtin(w->cx, "RawPointer");
    w->obj = add(DCL_CLASS, "Obj", w->module, 0, NULL);
    w->Obj = ty_nominal(w->cx, w->obj, NULL, 0);
    w->Tuple = pair_type(w->cx, w->Obj, w->Obj);
    w->Nested = pair_type(w->cx, w->Tuple, w->Int64);
    w->Void = ty_void(w->cx);
    w->proto = add(DCL_PROTOCOL, "Error", w->swift, 0, NULL);
    w->Error = ty_exist(w->cx, &w->proto, 1, NULL, false, NULL, 0);
    const Dcl *shape = add(DCL_PROTOCOL, "Shape", w->module, 0, NULL);
    w->Exist = ty_exist(w->cx, &shape, 1, NULL, false, NULL, 0);
    add_enums(w);
    add_classes(w);
    add_structs(w);
    w->a_let = add(DCL_VAR, "fixed", w->module, DCL_F_LET, w->Obj);
    w->a_var = add(DCL_VAR, "free", w->module, 0, w->Obj);
    w->m = ir_module_new(w->cx);
    return w;
}

void world_free(World *w) {
    one_test_cx_free(w->cx);
    for (uint32_t n = 0; n < fake_count; n++) { free(fakes[n]->members); free(fakes[n]); }
    free(fakes);
    fakes = NULL;
    fake_count = fake_cap = 0;
    the_world = NULL;
    free(w);
}

const Ty *world_struct(World *w, const char *name, uint32_t fields) {
    const Dcl *d = add(DCL_STRUCT, name, w->module, 0, NULL);
    for (uint32_t n = 0; n < fields; n++) field(d, one_printf(w->cx->arena, "f%u", n), w->Obj, false);
    return ty_nominal(w->cx, d, NULL, 0);
}

/* ---- Building ---- */

IrSlotTy slot(const Ty *ty, IrConv conv) { return (IrSlotTy){.ty = ty, .conv = conv}; }

static uint32_t length(const IrSlotTy *s, uint32_t most) {
    uint32_t n = 0;
    while (n < most && s[n].ty) n++;
    return n;
}

const IrSig *make_sig(World *w, const SigText *s) {
    return ir_sig(w->cx, &(IrSig){.rep = s->rep, .coro = s->coro, .async = s->async, .noescape = s->noescape,
        .params = s->params, .param_count = length(s->params, 6), .results = s->results, .result_count = length(s->results, 4),
        .yields = s->yields, .yield_count = length(s->yields, 3), .error = s->error.ty ? &s->error : NULL});
}

IrFunc *declare(World *w, const char *symbol, const IrSig *sig, const Dcl *decl) {
    IrFunc *f = ir_func(w->m, symbol, IR_EXTERNAL, sig, decl);
    f->is_declaration = true;
    return f;
}

IrB begin(World *w, const char *symbol, const IrSig *sig, const Dcl *decl) {
    return ir_builder(ir_func(w->m, one_printf(w->cx->arena, "%s", symbol), IR_PUBLIC, sig, decl));
}

IrValue *param(const IrB *b, uint32_t n) { return b->f->blocks.items[0]->params.items[n]; }

IrValue *op(IrB *b, IrOp o, IrAttrs at, uint32_t count, IrValue *const *operands) {
    IrInst *i = irb_inst(b, o, operands, count, &at, NULL, 0);
    return i->result_count ? i->results[0] : NULL;
}

IrValue *call(IrB *b, IrFunc *f, uint32_t flags, uint32_t count, IrValue *const *args) {
    IrValue *all[10] = {irb_func_ref(b, f)};
    for (uint32_t n = 0; n < count; n++) all[n + 1] = args[n];
    return op(b, IR_APPLY_OP, (IrAttrs){.flags = flags | (f->sig->async ? IR_F_AWAIT : 0)}, count + 1, all);
}

Tried try_call(IrB *b, IrFunc *f, uint32_t count, IrValue *const *args) {
    IrValue *all[10] = {irb_func_ref(b, f)};
    for (uint32_t n = 0; n < count; n++) all[n + 1] = args[n];
    Tried t = {.normal = irb_block(b), .error = irb_block(b)};
    for (uint32_t r = 0; r < f->sig->result_count; r++) {
        const IrSlotTy *s = &f->sig->results[r];
        if (!ir_conv_is_addr(s->conv)) t.result = irb_param(b, t.normal, s->ty, false, s->conv == IR_OUT_OWNED ? IR_OWNED : IR_NONE);
    }
    t.thrown = irb_param(b, t.error, f->sig->error->ty, false, IR_OWNED);
    IrSucc to[2] = {{t.normal, count + 1, 0}, {t.error, count + 1, 0}};
    op(b, IR_TRY_APPLY_OP, (IrAttrs){.succs = to, .succ_count = 2, .flags = f->sig->async ? IR_F_AWAIT : 0}, count + 1, all);
    irb_at(b, t.normal);
    return t;
}

/* ---- Refusals ---- */

void print_refusals(const World *w, uint32_t from) {
    for (uint32_t n = from; n < w->cx->refusals.count; n++) {
        const OneRefusal *r = &w->cx->refusals.items[n];
        printf("    refused: %s at %s\n", r->text, r->place);
    }
}

bool refused_with(const World *w, uint32_t from, OneWhy why) {
    return w->cx->refusals.count > from && w->cx->refusals.items[from].why == why;
}
