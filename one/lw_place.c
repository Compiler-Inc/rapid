/*
 * lw_place.c: places. An expression that names storage is found once, with its base and indexes; then it is read, written
 * or opened. Memory is touched only between the begin and the end of an access, and an access begins as late as it can:
 * in `a.x = f()`, f may still use a.
 */
#include "keypath.h"
#include "lw_foreign.h"
#include "lw_place.h"

bool lw_can_copy(LwFn *f, const Ty *lowered);                /* lw_ownership.c */
bool lw_may_take(LwFn *f, const IrValue *addr);
bool lw_opt_some(LwFn *f, const Ty *lowered, LwVal payload, IrValue *into, LwVal *out);   /* lw_optional.c */
bool lw_opt_none(LwFn *f, const Ty *lowered, IrValue *into, LwVal *out);

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, f->b.loc, "%s", what);
}
static bool bug(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACCESSORS, f->b.loc, "%s", what);
}
static LwPlace *no_place(bool refused) { (void)refused; return NULL; }

LwPlace *place_new(LwFn *f, PlaceKind kind, const Ty *formal) {
    LwPlace *p = ONE_NEW(f->cx->arena, LwPlace);
    p->kind = kind;
    p->formal = formal;
    p->pattern = tl_exact();
    p->loc = f->b.loc;
    return p;
}

LwPlace *lw_place_of_addr(LwFn *f, IrValue *addr, const Ty *formal) {
    LwPlace *p = place_new(f, PLACE_MEMORY, formal);
    p->addr = addr;
    p->is_bare = true;
    return p;
}

LwPlace *place_of_value(LwFn *f, LwVal v, const Ty *formal) {
    LwPlace *p = place_new(f, PLACE_VALUE, formal);
    p->self = v;
    return p;
}

bool place_in_memory(const LwPlace *p) {
    while (p->kind == PLACE_STRUCT_PART || p->kind == PLACE_TUPLE_PART || p->kind == PLACE_UNWRAPPED || p->kind == PLACE_OPENED) {
        p = p->base;
    }
    return p->kind == PLACE_MEMORY || p->kind == PLACE_FIELD;
}

/* A weak or unowned slot holds reference storage, even when the expression
 * names the strong value. Project only after loading that value. */
static bool reference_storage(const LwPlace *p) {
    return p->storage.is_ref || ty_is(p->formal, TY_REF) || (p->addr && ty_is(p->addr->ty, TY_REF));
}

static bool can_project_storage(const LwPlace *p) {
    return place_in_memory(p) && !reference_storage(p);
}

/* ---- Optionals in memory ---- */

static const Dcl *case_some(LwFn *f, const Ty *optional) {
    DclList cases;
    const Dcl *decl = ty_decl(place_value_type(optional));
    if (decl && dcl_cases(f->cx, decl, &cases)) {
        for (uint32_t i = 0; i < cases.count; i++) {
            const DclParam *params;
            uint32_t count;
            if (dcl_params(f->cx, cases.items[i], &params, &count) && count) return cases.items[i];
        }
    }
    unknown(f, "the cases of Optional are not known");
    return NULL;
}

/* Goes on where there is a value. Gives the block for the other case, in which nothing stands yet; NULL in code that is
 * never reached. */
static IrBlock *branch_on_some(LwFn *f, IrValue *optional, const Dcl *some) {
    if (!irb_reachable(&f->b)) return NULL;
    IrBlock *const blocks[2] = {irb_block(&f->b), irb_block(&f->b)};
    const IrCase cases[2] = {{.decl = some}, {.is_default = true}};
    irb_switch_enum(&f->b, optional, cases, blocks, 2);
    irb_at(&f->b, blocks[0]);
    return blocks[1];
}

/* A chain or a forced place leaves the Optional intact. Its sole payload starts at the same address. */
static IrValue *payload_address(LwFn *f, IrValue *optional, const Dcl *some) {
    return irb_inst(&f->b, IR_ENUM_DATA_ADDR_OP, &optional, 1, &(IrAttrs){.decl = some}, NULL, 0)->results[0];
}

static StrView file_id(LwFn *f) {
    const OneModule *m = f->cx->module;
    const char *path = f->cx->file < m->file_count ? m->files[f->cx->file].path : NULL;
    const char *slash = path ? strrchr(path, '/') : NULL;
    return sv_from_cstr(one_printf(f->cx->arena, "%s/%s", f->cx->options->module_name, slash ? slash + 1 : path ? path : ""));
}

static bool is_ascii(StrView s) {
    for (size_t i = 0; i < s.len; i++) if ((unsigned char)s.ptr[i] >= 0x80) return false;
    return true;
}

static bool trap_on_nil(LwFn *f, bool implicit) {
    StrView file = file_id(f);
    const Ty *word = ty_builtin(f->cx, "Word"), *flag = ty_builtin(f->cx, "Int1");
    LwVal args[5] = {
        lw_plain(irb_string(&f->b, file, IR_STR_UTF8)),
        lw_plain(irb_int(&f->b, word, (int64_t)file.len)),
        lw_plain(irb_int(&f->b, flag, is_ascii(file) ? -1 : 0)),
        lw_plain(irb_int(&f->b, word, f->b.loc.line)),
        lw_plain(irb_int(&f->b, flag, implicit ? -1 : 0)),
    };
    LwVal never;
    if (!lw_call_decl(f, dcl_known(f->cx, DCL_K_UNEXPECTED_NIL), NULL, args, 5, lw_want(LW_IGNORE), &never)) return false;
    if (irb_reachable(&f->b)) irb_unreachable(&f->b);        /* its type does not say that it never comes back */
    return true;
}

static IrValue *unwrapped_address(LwFn *f, const LwPlace *p, IrValue *optional) {
    const Dcl *some = case_some(f, p->base->formal);
    if (!some) return NULL;
    IrBlock *none = branch_on_some(f, optional, some), *here = f->b.block;
    if (none) {
        SrcLoc loc = f->b.loc;
        f->b.loc = p->loc;
        irb_at(&f->b, none);
        if (!trap_on_nil(f, p->index != 0)) return NULL;
        f->b.loc = loc;
        irb_at(&f->b, here);
    }
    return payload_address(f, optional, some);
}

/* ---- Accesses ---- */

static IrValue *begin_access(LwFn *f, IrValue *addr, IrAccess access, bool is_dynamic) {
    IrValue *a = irb_begin_access(&f->b, addr, access, is_dynamic);
    lw_push_end_access(f, a);
    return a;
}

static IrValue *open_inside(LwFn *f, IrValue *existential, const Ty *opened, IrAccess access) {
    const IrAttrs at = {.ty = opened, .flags = access == IR_ACCESS_READ ? 0u : IR_F_MUTABLE};
    return irb_inst(&f->b, IR_OPEN_EXISTENTIAL_ADDR_OP, &existential, 1, &at, NULL, 0)->results[0];
}

/* Says where the name of the property stands. */
static IrValue *field_address(LwFn *f, const LwPlace *p, IrValue *owner) {
    const SrcLoc outer = f->b.loc;
    f->b.loc = p->loc;
    const Ty *ty = lw_lowered(f, place_value_type(p->formal), p->pattern);
    if (p->storage.is_ref) ty = ty_ref(f->cx, p->storage.ref, ty);
    IrValue *addr = NULL;
    if (lw_class(f, ty).known) addr = irb_field(&f->b, owner, p->field);
    else unknown(f, "it is not known how a type is held");
    f->b.loc = outer;
    return addr;
}

IrValue *place_address(LwFn *f, LwPlace *p, IrAccess access) {
    IrValue *base = NULL;
    switch (p->kind) {
    case PLACE_MEMORY:
        return p->is_bare ? p->addr : begin_access(f, p->addr, access, p->is_dynamic);
    case PLACE_FIELD: {
        IrValue *object = p->self.v;
        if (p->base) {
            IrValue *slot = place_address(f, p->base, IR_ACCESS_READ);
            if (!slot) return NULL;
            object = irb_load_borrow(&f->b, slot);
            lw_push_end_borrow(f, object);
        }
        IrValue *addr = field_address(f, p, object);
        return !addr || p->is_bare ? addr : begin_access(f, addr, access, true);
    }
    case PLACE_STRUCT_PART: case PLACE_TUPLE_PART: case PLACE_UNWRAPPED: case PLACE_OPENED:
        base = can_project_storage(p->base) ? place_address(f, p->base, access) : lw_place_open(f, p->base, access);
        if (!base) return NULL;
        if (p->kind == PLACE_OPENED) return open_inside(f, base, p->formal, access);
        return p->kind == PLACE_STRUCT_PART ? field_address(f, p, base)
             : p->kind == PLACE_TUPLE_PART ? irb_elem(&f->b, base, p->index) : unwrapped_address(f, p, base);
    case PLACE_VALUE: case PLACE_ACCESSOR: case PLACE_KEYPATH: break;
    }
    bug(f, "something without memory is used as memory");
    return NULL;
}

/* ---- Weak and unowned storage ---- */

static IrValue *load_strong(LwFn *f, IrValue *storage) {
    return irb_inst(&f->b, IR_LOAD_REF_OP, &storage, 1, &(IrAttrs){.flags = IR_F_COPY}, NULL, 0)->results[0];
}

bool place_strong(LwFn *f, LwVal storage, LwVal *out) {
    if (!storage.v || !ty_is(storage.v->ty, TY_REF)) return bug(f, "a strong reference is read as a weak one");
    if (storage.v->is_addr) { *out = lw_own(f, load_strong(f, storage.v)); return true; }
    IrValue *memory = irb_alloc_stack(&f->b, storage.v->ty, NULL);
    lw_put(f, storage, memory);
    IrValue *strong = load_strong(f, memory);
    irb_destroy_addr(&f->b, memory);
    irb_dealloc_stack(&f->b, memory);
    *out = lw_own(f, strong);
    return true;
}

/* The memory does not keep the object alive: the value goes at once, as soon as it is stored. */
void place_store_ref(LwFn *f, LwVal strong, IrValue *into, uint32_t how) {
    IrValue *const both[2] = {lw_forward(f, strong), into};
    if (!both[0]) return;
    irb_inst(&f->b, IR_STORE_REF_OP, both, 2, &(IrAttrs){.flags = how}, NULL, 0);
    irb_destroy(&f->b, both[0]);
}

/* ---- Reading ---- */

static const Ty *wanted_type(LwFn *f, const LwPlace *p, LwWant want) {
    return lw_lowered(f, place_value_type(p->formal), want.pattern);
}

static bool known_class(LwFn *f, const Ty *lowered, TlClass *out) {
    *out = lw_class(f, lowered);
    return out->known || unknown(f, "it is not known how a type is held");
}

/* What cannot be copied is taken away or looked at where it lies; then the access stays open as long as the scope. */
static bool read_uncopyable(LwFn *f, LwPlace *p, LwWant want, bool address_only, LwVal *out) {
    *out = lw_plain(NULL);
    if (want.use == LW_IGNORE && !want.is_read) return true;
    if (want.use == LW_IGNORE) {
        const LwScope access = lw_scope(f);
        IrValue *looked_at = place_address(f, p, IR_ACCESS_READ);
        lw_mark_read(&f->b, want, looked_at);
        lw_end_scope(f, access);
        return looked_at != NULL;
    }
    if (want.use == LW_ANY || want.use == LW_BORROWED) {
        *out = lw_plain(place_address(f, p, IR_ACCESS_READ));
        return out->v != NULL;
    }
    IrValue *own = !address_only ? NULL : want.use == LW_INTO ? want.into : lw_temp(f, wanted_type(f, p, want));
    const LwScope scope = lw_scope(f);
    IrValue *addr = place_address(f, p, IR_ACCESS_MODIFY);
    if (!addr || !lw_may_take(f, addr)) return false;
    if (addr->ty != wanted_type(f, p, want)) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OWNERSHIP, p->loc, "a value is moved that is held in another way");
    }
    if (address_only) irb_copy_addr(&f->b, addr, own, IR_F_TAKE | IR_F_INIT);
    else own = irb_load(&f->b, addr, IR_F_TAKE);
    lw_end_scope(f, scope);
    *out = address_only && want.use == LW_INTO ? lw_plain(NULL) : lw_own(f, own);
    return true;
}

/* The value is copied out before the access ends. Memory for it outlives the access, so it is made first. */
static bool read_memory(LwFn *f, LwPlace *p, LwWant want, LwVal *out) {
    TlClass c;
    if (!known_class(f, wanted_type(f, p, want), &c)) return false;
    if (!c.copyable && !ty_is(p->formal, TY_REF)) return read_uncopyable(f, p, want, c.address_only, out);
    IrValue *memory = NULL;
    if (c.address_only && want.use != LW_IGNORE) {
        memory = want.use == LW_INTO ? want.into : lw_temp(f, wanted_type(f, p, want));
    }
    LwScope scope = lw_scope(f);
    IrValue *addr = place_address(f, p, IR_ACCESS_READ);
    if (!addr) return false;
    LwVal v = lw_plain(addr);
    lw_mark_read(&f->b, want, addr);
    if (ty_is(addr->ty, TY_REF)) {
        if (!place_strong(f, v, &v)) return false;
    } else if (addr->ty != wanted_type(f, p, want)) {
        v = lw_copy(f, v);
        if (!place_adapt(f, &v, place_value_type(p->formal), p->pattern, want.pattern)) return false;
    }
    if (memory) lw_put(f, v, memory);
    IrValue *held = memory || want.use == LW_IGNORE ? memory : lw_forward(f, v);
    lw_end_scope(f, scope);
    *out = want.use == LW_INTO && memory ? lw_plain(NULL) : lw_own(f, held);
    return true;
}

static bool is_bare_memory(const LwPlace *p) {
    while (p->kind == PLACE_STRUCT_PART || p->kind == PLACE_TUPLE_PART) p = p->base;
    return p->kind == PLACE_MEMORY && p->is_bare;
}

/* A part of a value: nothing is copied but what is wanted. */
static bool read_part(LwFn *f, LwPlace *p, LwVal *out) {
    LwVal base;
    if (p->kind == PLACE_VALUE) { *out = lw_plain(p->self.v); return true; }
    if (!place_read_value(f, p->base, lw_want(LW_BORROWED), &base)) return false;
    if (!base.v) return bug(f, "a part of nothing is read");
    *out = lw_plain(p->kind == PLACE_STRUCT_PART ? irb_field(&f->b, base.v, p->field) : irb_elem(&f->b, base.v, p->index));
    return true;
}

static bool read_any(LwFn *f, LwPlace *p, LwWant want, LwVal *out) {
    if (p->kind == PLACE_ACCESSOR) return place_get(f, p, want, out);
    if (p->kind == PLACE_KEYPATH) return keypath_get(f, p, want, out);
    if (place_in_memory(p) && !is_bare_memory(p)) return read_memory(f, p, want, out);
    if (is_bare_memory(p) || p->kind == PLACE_UNWRAPPED || p->kind == PLACE_OPENED) {
        IrValue *addr = place_address(f, p, IR_ACCESS_READ);
        *out = lw_plain(addr);
        lw_mark_read(&f->b, want, addr);
        return addr != NULL;
    }
    return read_part(f, p, out);
}

bool place_read_value(LwFn *f, LwPlace *p, LwWant want, LwVal *out) {
    if (!read_any(f, p, want, out)) return false;
    if (out->v && ty_is(out->v->ty, TY_REF) && !place_strong(f, *out, out)) return false;
    if (out->v && out->v->ty != wanted_type(f, p, want)) {
        *out = lw_copy(f, *out);
        if (!place_adapt(f, out, place_value_type(p->formal), p->pattern, want.pattern)) return false;
    }
    *out = lw_finish(f, *out, want);
    return true;
}

/* A weak or unowned place as it is stored: only a capture list wants that. */
static bool read_ref(LwFn *f, LwPlace *p, LwWant want, LwVal *out) {
    const Ty *lowered = lw_type(f, p->formal);
    LwVal strong;
    if (!place_read_value(f, p, lw_want(LW_OWNED), &strong)) return false;
    IrValue *into = want.use == LW_INTO ? want.into : lw_temp(f, lowered);
    place_store_ref(f, strong, into, IR_F_INIT);
    *out = want.use == LW_INTO ? lw_plain(NULL) : lw_finish(f, lw_own(f, into), want);
    return true;
}

bool lw_place_read(LwFn *f, LwPlace *p, LwWant want, LwVal *out) {
    uint32_t mark = one_mark(f->cx);
    bool is_ref = ty_is(p->formal, TY_REF);
    return (is_ref ? read_ref(f, p, want, out) : place_read_value(f, p, want, out)) && one_clean_since(f->cx, mark);
}

/* ---- Writing ---- */

/* An object is assigned, memory is moved. In both cases the initialization pass decides whether anything was there. */
static void put_over(LwFn *f, LwVal value, IrValue *addr) {
    IrValue *v = lw_forward(f, value);
    if (!v) return;
    if (v->is_addr) irb_copy_addr(&f->b, v, addr, IR_F_TAKE);
    else irb_assign(&f->b, v, addr);
}

static const Dcl *copy_method_decl(LwFn *f, const Ty *target, const Dcl *fallback) {
    const Dcl *cls = ty_decl(target);
    for (const Ty *cur = target; cls && ty_is(cur, TY_NOMINAL); cur = ty_superclass(f->cx, cur, f->sig), cls = ty_decl(cur)) {
        DclList found = {0};
        if (dcl_lookup(f->cx, cls, sv_from_cstr("copy"), &found)) {
            for (uint32_t i = 0; i < found.count; i++) {
                if (found.items[i]->kind == DCL_FUNC) return found.items[i];
            }
        }
    }
    if (ty_is(target, TY_EXIST)) {
        for (uint32_t p = 0; p < target->as.exist.proto_count; p++) {
            DclList found = {0};
            if (dcl_lookup(f->cx, target->as.exist.protos[p], sv_from_cstr("copy"), &found)) {
                for (uint32_t i = 0; i < found.count; i++) {
                    if (found.items[i]->kind == DCL_FUNC) return found.items[i];
                }
            }
        }
    }
    return fallback;
}

/* Sends Objective-C `-copyWithZone:nil` to `obj` (borrowed) and casts the returned AnyObject into `dst` (type `to`).
 * For `fail != NULL`, branches to `fail` instead of trapping (used for Optional properties). */
static bool copy_object_into(LwFn *f, IrValue *obj, const Ty *to, const Dcl *decl, IrValue *src, IrValue *dst, IrBlock *fail) {
    const Ty *any_obj = ty_exist(f->cx, NULL, 0, NULL, true, NULL, 0);
    const Ty *raw_ptr = ty_builtin(f->cx, "RawPointer");
    const Ty *word = ty_builtin(f->cx, "Word");
    if (!any_obj || !raw_ptr || !word) return unknown(f, "the types for @NSCopying are not known");
    const IrSlotTy params[2] = {
        {.ty = raw_ptr, .conv = IR_IN_TRIVIAL},
        {.ty = obj->ty, .conv = IR_IN_GUARANTEED},
    };
    const IrSlotTy result = {.ty = any_obj, .conv = IR_OUT_OWNED};
    const IrSig sig = {.rep = IR_REP_OBJC_METHOD, .params = params, .param_count = 2,
                       .results = &result, .result_count = 1};
    const IrAttrs at = {.decl = copy_method_decl(f, to, decl), .sig = ir_sig(f->cx, &sig), .text = sv_from_cstr("copyWithZone:")};
    IrValue *func = irb_inst(&f->b, IR_OBJC_METHOD_OP, &obj, 1, &at, NULL, 0)->results[0];
    IrValue *zero = irb_int(&f->b, word, 0);
    IrValue *nil_zone = irb_builtin(&f->b, "inttoptr_Word", NULL, raw_ptr, &zero, 1);
    IrValue *const args[2] = {nil_zone, obj};
    IrValue *copied = irb_apply(&f->b, func, NULL, args, 2, 0);
    irb_store(&f->b, copied, src, IR_F_INIT);
    IrValue *both[2] = {src, dst};
    if (!fail) {
        const IrAttrs cast = {.ty = any_obj, .ty2 = to};
        irb_inst(&f->b, IR_UNCONDITIONAL_CAST_OP, both, 2, &cast, NULL, 0);
    } else {
        IrBlock *ok = irb_block(&f->b);
        IrSucc succs[2] = {{ok, 2, 0}, {fail, 2, 0}};
        const IrAttrs cast = {.ty = any_obj, .ty2 = to, .number = IR_CAST_TAKE_ALWAYS, .succs = succs, .succ_count = 2};
        irb_inst(&f->b, IR_CHECKED_CAST_ADDR_BR_OP, both, 2, &cast, NULL, 0);
        irb_at(&f->b, ok);
    }
    return true;
}

/* Copies a value for an `@NSCopying` property using `-copyWithZone:nil`, consuming `value`. */
static bool copy_nscopying(LwFn *f, const LwPlace *p, LwVal value, LwVal *out) {
    const Ty *formal = p->formal;
    const Ty *any_obj = ty_exist(f->cx, NULL, 0, NULL, true, NULL, 0);
    const Ty *wrapped = ty_wrapped(f->cx, formal);
    const Ty *target = wrapped ? wrapped : formal;
    const Ty *lowered_target = lw_type(f, target);
    if (!any_obj) return unknown(f, "the types for @NSCopying are not known");
    if (!ty_is_class(f->cx, lowered_target, f->sig) && !ty_is_object_existential(lowered_target)) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CLASSES, f->b.loc, "an @NSCopying property holds no object");
    }
    IrValue *src = lw_temp(f, any_obj);
    IrValue *dst = lw_temp(f, lowered_target);
    if (!wrapped) {
        IrValue *obj = lw_borrowed(f, value);
        if (!copy_object_into(f, obj, target, p->field, src, dst, NULL)) return false;
        IrValue *old = lw_forward(f, value);
        if (old) irb_destroy(&f->b, old);
        *out = lw_own(f, dst);
        return true;
    }
    const Dcl *some = case_some(f, formal);
    if (!some) return false;
    const Ty *lowered_opt = lw_type(f, formal);
    IrValue *held = lw_forward(f, value);
    if (!held) return false;
    IrValue *result = lw_temp(f, lowered_opt);
    IrBlock *none_blk = irb_block(&f->b), *fail_blk = irb_block(&f->b), *done_blk = irb_block(&f->b);
    IrBlock *some_blk = irb_block(&f->b);
    IrValue *payload = irb_param(&f->b, some_blk, lowered_target, false, held->own);
    IrValue *none_held = irb_param(&f->b, none_blk, lowered_opt, false, held->own);
    const IrCase cases[2] = {{.decl = some}, {.is_default = true}};
    IrBlock *const dests[2] = {some_blk, none_blk};
    irb_switch_enum(&f->b, held, cases, dests, 2);

    irb_at(&f->b, some_blk);
    if (!copy_object_into(f, payload, target, p->field, src, dst, fail_blk)) return false;
    if (payload->own == IR_OWNED) irb_destroy(&f->b, payload);
    LwVal wrapped_val;
    if (!lw_opt_some(f, lowered_opt, lw_own(f, dst), result, &wrapped_val)) return false;
    if (irb_reachable(&f->b)) irb_br(&f->b, done_blk, NULL, 0);

    irb_at(&f->b, fail_blk);
    if (payload->own == IR_OWNED) irb_destroy(&f->b, payload);
    LwVal none_val;
    if (!lw_opt_none(f, lowered_opt, result, &none_val)) return false;
    if (irb_reachable(&f->b)) irb_br(&f->b, done_blk, NULL, 0);

    irb_at(&f->b, none_blk);
    if (none_held->own == IR_OWNED) irb_destroy(&f->b, none_held);
    if (!lw_opt_none(f, lowered_opt, result, &none_val)) return false;
    if (irb_reachable(&f->b)) irb_br(&f->b, done_blk, NULL, 0);

    irb_at(&f->b, done_blk);
    *out = lw_own(f, result);
    return true;
}

static bool write_memory(LwFn *f, LwPlace *p, LwVal value) {
    LwScope scope = lw_scope(f);
    /* A thunk around a function is made before the access begins. */
    if (value.v && !ty_is(p->formal, TY_REF) && !place_adapt(f, &value, p->formal, tl_exact(), p->pattern)) return false;
    if (value.v && p->storage.copies && !ty_is(p->formal, TY_REF) && !copy_nscopying(f, p, value, &value)) return false;
    IrValue *addr = place_address(f, p, IR_ACCESS_MODIFY);
    if (!addr) return false;
    if (value.v && ty_is(addr->ty, TY_REF) && !ty_is(value.v->ty, TY_REF)) {
        place_store_ref(f, value, addr, IR_F_ASSIGN);
    } else {
        if (value.v && value.v->ty != addr->ty) return bug(f, "a value of another type is assigned");
        put_over(f, value, addr);
    }
    lw_end_scope(f, scope);
    return true;
}

/* A value without a LwVal.v is `()`: there is nothing to store, but a setter must still run. */
bool lw_place_write(LwFn *f, LwPlace *p, LwVal value) {
    uint32_t mark = one_mark(f->cx);
    if (p->kind == PLACE_VALUE) return bug(f, "a value is written to");
    bool ok = p->kind == PLACE_ACCESSOR ? place_set(f, p, value) : p->kind == PLACE_KEYPATH ? keypath_set(f, p, value) :
              write_memory(f, p, value);
    return ok && one_clean_since(f->cx, mark);
}

/* ---- Opening ---- */

typedef struct WriteBack { LwPlace *to; IrValue *temp; } WriteBack;

static void run_write_back(LwFn *f, void *data, bool on_error) {
    (void)on_error;                                          /* a change made before an error stays made */
    const WriteBack *w = data;
    LwScope scope = lw_scope(f);
    IrValue *v = lw_forward(f, lw_own(f, w->temp));
    lw_place_write(f, w->to, lw_own(f, v));
    lw_end_scope(f, scope);
}

/* The same place for a read and a write: what is around it is opened once and stays open. */
static LwPlace *pin(LwFn *f, LwPlace *p) {
    LwPlace *pinned = ONE_NEW(f->cx->arena, LwPlace);
    if (p->kind != PLACE_ACCESSOR && p->kind != PLACE_KEYPATH) {
        IrValue *addr = place_address(f, p, IR_ACCESS_MODIFY);
        if (!addr) return NULL;
        *pinned = *p;
        pinned->kind = PLACE_MEMORY;
        pinned->addr = addr;
        pinned->is_bare = true;
        return pinned;
    }
    *pinned = *p;
    pinned->is_pinned = true;
    if (!p->base || p->storage.set_nonmutating) return pinned;
    IrValue *base = lw_place_open(f, p->base, IR_ACCESS_MODIFY);
    if (!base) return NULL;
    pinned->base = lw_place_of_addr(f, base, p->base->formal);
    return pinned;
}

/* Read into memory of our own, changed there, and written back when the scope ends, however it ends. */
static IrValue *open_temporary(LwFn *f, LwPlace *p) {
    IrValue *temp = lw_temp(f, lw_type(f, place_value_type(p->formal)));
    WriteBack *w = ONE_NEW(f->cx->arena, WriteBack);
    *w = (WriteBack){pin(f, p), temp};
    LwVal none;
    if (!w->to || !place_read_value(f, w->to, lw_into(temp), &none)) return NULL;
    lw_push_cleanup(f, run_write_back, w);
    return temp;
}

/* To look at only: memory with a copy. */
static IrValue *open_copy(LwFn *f, LwPlace *p) {
    if (p->kind == PLACE_VALUE && p->self.v && p->self.v->is_addr && !ty_is(p->formal, TY_REF)) return p->self.v;
    IrValue *temp = lw_temp(f, lw_type(f, place_value_type(p->formal)));
    LwVal none;
    if (!place_read_value(f, p, lw_into(temp), &none)) return NULL;
    lw_push_destroy_addr(f, temp);
    return temp;
}

/* Whether the memory itself can be lent: it holds the type that everybody expects at such a place. */
static bool can_lend(LwFn *f, const LwPlace *p) {
    if (p->kind == PLACE_VALUE || p->kind == PLACE_ACCESSOR || p->kind == PLACE_KEYPATH || reference_storage(p) ||
        p->storage.copies) return false;
    return lw_lowered(f, p->formal, p->pattern) == lw_type(f, p->formal);
}

IrValue *lw_place_open(LwFn *f, LwPlace *p, IrAccess access) {
    uint32_t mark = one_mark(f->cx);
    IrValue *addr = NULL;
    if (access == IR_ACCESS_READ && !(can_lend(f, p) && place_in_memory(p))) addr = open_copy(f, p);
    else if (can_lend(f, p)) addr = place_address(f, p, access);
    else if (p->kind == PLACE_VALUE) bug(f, "a value is changed in place");
    else if (p->kind == PLACE_ACCESSOR) addr = place_modify(f, p);
    else if (p->kind == PLACE_KEYPATH) addr = keypath_modify(f, p);
    if (!addr && one_clean_since(f->cx, mark)) addr = open_temporary(f, p);
    return one_clean_since(f->cx, mark) ? addr : NULL;
}

IrValue *lw_place_open_at(LwFn *f, LwPlace *p, IrAccess access, SrcLoc at) {
    const SrcLoc outer = f->b.loc;
    if (at.line) f->b.loc = at;
    IrValue *addr = lw_place_open(f, p, access);
    f->b.loc = outer;
    return addr;
}

/* ---- Globals ---- */

static bool runs_in_order(LwFn *f, const Dcl *var) {
    if (var->file == UINT32_MAX || !var->parent || var->parent->kind != DCL_MODULE) return false;
    return one_is_script_file(f->cx->module, var->file);
}

/* The addressor runs the initial value first if nobody has yet. Code in the order of a main file needs none, nor does C. */
static IrValue *global_address(LwFn *f, const Dcl *var, const DclStorage *st, const Ty *formal) {
    if (!one_use(f->cx, ONE_LOWER, ONE_CAP_GLOBALS, f->b.loc)) return NULL;
    const DclReach reach = dcl_reach(f->cx, var);
    const bool is_foreign = reach == DCL_C || reach == DCL_INLINE_C || (reach == DCL_OBJC && dcl_foreign(f->cx, var));
    const char *symbol = is_foreign ? sym_foreign(f->cx, var) : sym_global(f->cx, var);
    SymLink link;
    if (!symbol || !sym_link_data(f->cx, var, NULL, &link)) { unknown(f, "the symbol of a global is not known"); return NULL; }
    const Ty *ty = lw_type(f, place_value_type(formal));
    if (st->is_ref) ty = ty_ref(f->cx, st->ref, ty);
    if (!lw_class(f, ty).known) { unknown(f, "it is not known how a type is held"); return NULL; }
    IrLinkage linkage = link.defined_here ? link.linkage : link.weak_import ? IR_EXTERNAL_WEAK : IR_EXTERNAL;
    IrGlobal *g = ir_global(f->m, symbol, linkage, ty, var);
    if (!g) return NULL;
    if (var->flags & DCL_F_LET) g->is_let = true;
    if (is_foreign || runs_in_order(f, var)) return irb_global_addr(&f->b, g, false);
    if (!g->addressor) g->addressor = lw_func(f, (TlFuncRef){.decl = var, .entry = TL_ENTRY_ADDRESSOR});
    return g->addressor ? irb_global_addr(&f->b, g, true) : NULL;
}

/* The linker gives every image this symbol, which stands at its header. */
bool lw_expr_image_handle(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    IrGlobal *g = ir_global(f->m, "__dso_handle", IR_EXTERNAL, ty_builtin(f->cx, "Word"), NULL);
    if (!g) return false;
    IrValue *addr = irb_global_addr(&f->b, g, false);
    IrValue *at = irb_inst(&f->b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0];
    *out = lw_plain(irb_struct(&f->b, lw_type(f, e->ty), &at, 1));
    return true;
}

/* ---- Finding ---- */

static bool storage_of(LwFn *f, const Dcl *decl, DclStorage *out) {
    return dcl_storage(f->cx, decl, out) || unknown(f, "it is not known how a property is stored");
}

LwPlace *lw_place_of_var(LwFn *f, const LwVar *var, const Ty *formal) {
    LwPlace *p = lw_place_of_addr(f, var->addr, formal);
    p->pattern = var->pattern;
    return p;
}

/* The memory of a local variable. */
static LwPlace *place_of_var(LwFn *f, const LwVar *var, const Ty *formal, bool is_constant) {
    LwPlace *p = lw_place_of_var(f, var, formal);
    p->is_bare = is_constant;
    p->is_dynamic = var->box != NULL || (var->global && !(var->decl->flags & DCL_F_LET));
    return p;
}

LwPlace *place_of_storage(LwFn *f, const Dcl *storage, const Ty *formal, LwPlace *base, LwVal self) {
    DclStorage st;
    if (!storage_of(f, storage, &st)) return NULL;
    LwPlace *p = NULL;
    const bool is_member = dcl_nominal(f->cx, storage) && !(storage->flags & DCL_F_STATIC);
    const LwVar *var = is_member ? NULL : lw_var(f, storage);
    if (var && var->addr) return place_of_var(f, var, formal, false);
    if (!is_member) {
        IrValue *addr = global_address(f, storage, &st, formal);
        if (!addr) return NULL;
        p = place_new(f, PLACE_MEMORY, formal);
        p->addr = addr;
    } else if (base && place_in_memory(base) && ty_is(base->formal, TY_NOMINAL) &&
               base->formal->as.nominal.decl->kind == DCL_CLASS && !base->storage.is_ref) {
        if (!one_use(f->cx, ONE_LOWER, ONE_CAP_CLASSES, f->b.loc)) return NULL;
        p = place_new(f, PLACE_FIELD, formal);
        p->base = base;
    } else if (base) {
        p = place_new(f, PLACE_STRUCT_PART, formal);
        p->base = base;
    } else if (self.v && !self.v->is_addr && ty_is_class(f->cx, self.v->ty, f->sig)) {
        if (!one_use(f->cx, ONE_LOWER, ONE_CAP_CLASSES, f->b.loc)) return NULL;
        p = place_new(f, PLACE_FIELD, formal);
        p->self = self;
    } else {
        return no_place(bug(f, "a property of nothing"));
    }
    p->field = storage;
    p->storage = st;
    p->is_dynamic = !is_member;
    p->is_bare = !st.settable;
    if (is_member) p->pattern = tl_of_decl(f->cx, storage);
    return p;
}

static LwPlace *find_local(LwFn *f, const TtExpr *e, const LwVar *var) {
    if (!var->addr) return place_of_value(f, lw_plain(var->value), e->ty);
    /* Nobody can break into the setting of a `let`: no access, also when that happens later. */
    return place_of_var(f, var, e->ty, !e->lvalue || (var->decl->flags & DCL_F_LET));
}

/* A part of a value that cannot be copied may be moved on its own, so the value is not lent as a whole. */
static bool stays_where_it_is(LwFn *f, const TtExpr *e) {
    const bool has_place = e->kind == TT_E_VAR || e->kind == TT_E_MEMBER || e->kind == TT_E_ELEM;
    return has_place && !ty_is(e->ty, TY_METATYPE) && !lw_can_copy(f, lw_type(f, e->ty));
}

static bool is_own_self(const LwFn *f, const TtExpr *e) {
    const Dcl *here = f->body ? f->body->decl : NULL;        /* NULL: a closure */
    return here && e && e->kind == TT_E_VAR && e->as.ref.decl == dcl_self_param(f->cx, here);
}

static bool touches_memory(const TtRef *ref, const DclStorage *st);

/* Project stored reads of an indirect self before loading. Copying the
 * entire aggregate first separates a field borrow from its read access. */
static const TtExpr *projected_base(LwFn *f, const TtExpr *e, bool read, bool stored_read) {
    if (e->kind == TT_E_LOAD) {
        if (e->as.load.hop.actor || e->as.load.can_throw || e->as.load.is_async) return NULL;
        e = e->as.load.place;
    }
    /* The address of a reference in the aggregate is not the address of the object it points to. */
    if (e && ty_is_class(f->cx, e->ty, f->sig) && !(stored_read && ty_is(e->ty, TY_NOMINAL))) return NULL;
    if (e && is_own_self(f, e) && f->func->sig->result_count == 1 &&
        f->func->sig->results[0].conv == IR_OUT_GUARANTEED_ADDRESS) return e;
    if (e && (!ty_is_class(f->cx, e->ty, f->sig) || (stored_read && ty_is(e->ty, TY_NOMINAL)))) {
        const TtExpr *cur = e;
        while (cur) {
            if (cur->kind == TT_E_LOAD && !cur->as.load.hop.actor && !cur->as.load.can_throw && !cur->as.load.is_async) {
                cur = cur->as.load.place;
                continue;
            }
            DclStorage st;
            if (cur->kind == TT_E_MEMBER && cur->as.ref.base && cur->as.ref.decl &&
                ty_is(cur->as.ref.base->ty, TY_NOMINAL) && cur->as.ref.base->ty->as.nominal.decl->kind == DCL_STRUCT &&
                dcl_storage(f->cx, cur->as.ref.decl, &st) && touches_memory(&cur->as.ref, &st) && !st.is_ref) {
                cur = cur->as.ref.base;
                continue;
            }
            break;
        }
        /* Borrow a value payload through its getter. Loading a class reference
         * ends the access to its slot before the next object is accessed. */
        if (read && cur && cur->kind == TT_E_OPT_BIND && cur->lvalue && !ty_is_class(f->cx, e->ty, f->sig)) return e;
        /* A stored path into a local can lend the field's address directly
         * to the getter. Its access must cover the call that borrows it. */
        if (read && cur && cur != e && cur->kind == TT_E_VAR && cur->as.ref.decl && cur->as.ref.decl->kind == DCL_VAR) {
            const LwVar *var = lw_var(f, cur->as.ref.decl);
            if (var && var->addr && !var->box && !var->global) return e;
        }
        if (is_own_self(f, cur) && f->func->sig->param_count) {
            const IrConv conv = f->func->sig->params[f->func->sig->param_count - 1].conv;
            if (conv == IR_INDIRECT_IN_GUARANTEED || (stored_read && conv == IR_INDIRECT_INOUT)) return e;
        }
    }
    return e && stays_where_it_is(f, e) ? e : NULL;
}

/* The base of a member: a place if the tree says so, else a value that lives until the scope ends. */
static bool find_base(LwFn *f, const TtRef *ref, IrAccess access, const DclStorage *field, LwPlace **place, LwVal *value) {
    *place = NULL;
    *value = lw_plain(NULL);
    if (!ref->base) return true;
    const bool read = field && access == IR_ACCESS_READ && !(ref->decl->flags & (DCL_F_ASYNC | DCL_F_THROWS));
    const TtExpr *base = ref->base->lvalue ? ref->base : projected_base(f, ref->base, read, read && touches_memory(ref, field));
    if (!base) return lw_expr(f, ref->base, lw_want(LW_BORROWED), value);
    *place = place_find(f, base, ref->base->lvalue ? access : IR_ACCESS_READ);
    return *place != NULL;
}

static bool touches_memory(const TtRef *ref, const DclStorage *st) {
    return ref->direct_storage || (ref->dispatch == TT_DIRECT && st->stored && st->direct_here);
}

bool place_is_global(LwFn *f, const TtExpr *e) {
    if (e->kind != TT_E_VAR && e->kind != TT_E_MEMBER) return false;
    const Dcl *d = e->as.ref.decl;
    DclStorage st;
    if (d->kind != DCL_VAR || dcl_is_in_code(d) || lw_var(f, d)) return false;
    if (d->parent && d->parent->kind != DCL_MODULE && !(d->flags & DCL_F_STATIC)) return false;
    return dcl_storage(f->cx, d, &st) && touches_memory(&e->as.ref, &st);
}

static bool in_own_init(const LwFn *f, const TtExpr *base, const DclStorage *st) {
    const Dcl *here = f->body ? f->body->decl : NULL;
    return (st->written & PLACE_ACC(DCL_INIT_ACC)) && here && here->kind == DCL_INIT && is_own_self(f, base);
}

/* A setter that changes nothing in self gets it as a value. The init accessor cannot: self may have no value yet. */
static const TtExpr *self_to_init(const LwFn *f, const TtRef *ref, const DclStorage *st, IrAccess access) {
    const TtExpr *base = ref->base;
    if (access != IR_ACCESS_MODIFY || !base || base->kind != TT_E_LOAD) return NULL;
    return in_own_init(f, base->as.load.place, st) ? base->as.load.place : NULL;
}

/* An init accessor has no `self`, only the memory of the properties that it names. lw_init_accessor has bound them. */
static const LwVar *lent_property(LwFn *f, const TtRef *ref) {
    const Dcl *here = f->body ? f->body->decl : NULL;
    if (!here || here->kind != DCL_ACCESSOR || here->acc != DCL_INIT_ACC || !is_own_self(f, ref->base)) return NULL;
    return lw_var(f, ref->decl);
}

static LwPlace *place_of_accessor(LwFn *f, const TtExpr *e, const TtRef *ref, const DclStorage *st) {
    if (!one_use(f->cx, ONE_LOWER, ONE_CAP_ACCESSORS, e->loc)) return NULL;
    LwPlace *p = place_new(f, PLACE_ACCESSOR, e->ty);
    p->loc = e->loc;
    p->ref = ref;
    p->storage = *st;
    return p;
}

/* A property for which the header names two functions, `getter:T.x()`, has no memory: it is read like any other computed one. */
static bool is_of_header(LwFn *f, const Dcl *d) {
    const bool alone = d->kind == DCL_VAR && (!d->parent || d->parent->kind == DCL_MODULE || (d->flags & DCL_F_STATIC));
    return alone && dcl_foreign(f->cx, d) && !lw_is_c_function(f, d) && dcl_reach(f->cx, d) == DCL_C;
}

/* A variable or constant of a header. A constant has no memory, and what lies in that of a variable has the type of C:
 * it is brought over when it is read. Only what is the same in both languages can be changed in place. */
static LwPlace *find_in_header(LwFn *f, const TtExpr *e, const TtRef *ref, const DclStorage *st, IrAccess access) {
    LwVal v;
    if (access == IR_ACCESS_READ || !st->settable) {
        return lw_c_global_read(f, ref->decl, lw_want(LW_ANY), &v) ? place_of_value(f, v, e->ty) : NULL;
    }
    if (st->stored && lw_class(f, lw_type(f, e->ty)).trivial) return place_of_storage(f, ref->decl, e->ty, NULL, lw_plain(NULL));
    return no_place(lw_refuse(f, ONE_WHY_TODO, ONE_CAP_C_INTEROP, e->loc, "a variable of a header is changed that holds an object"));
}

bool place_refuse_copying(LwFn *f, const DclStorage *st) {
    (void)f;
    (void)st;
    return false;
}

static LwPlace *find_storage(LwFn *f, const TtExpr *e, const TtRef *ref, const TtCall *call, IrAccess access) {
    LwPlace *base;
    LwVal self;
    DclStorage st;
    const LwVar *lent = call ? NULL : lent_property(f, ref);
    if (lent) return find_local(f, e, lent);
    if (!storage_of(f, ref->decl, &st)) return NULL;
    const TtExpr *unset_self = self_to_init(f, ref, &st, access);
    if (unset_self) {
        base = place_find(f, unset_self, access);
        self = lw_plain(NULL);
        if (!base) return NULL;
    } else if (!find_base(f, ref, access, call ? NULL : &st, &base, &self)) {
        return NULL;
    }
    if (!base && self.v && !ty_is_class(f->cx, self.v->ty, f->sig) && !ty_is(self.v->ty, TY_METATYPE)) {
        base = place_of_value(f, self, ref->base->ty);
    }
    if (!call && is_of_header(f, ref->decl)) return find_in_header(f, e, ref, &st, access);
    if (!call && touches_memory(ref, &st)) {
        LwPlace *part = place_of_storage(f, ref->decl, e->ty, base, self);
        /* Direct stored writes (inside init on self, or final unobserved properties) do not call the setter or copyWithZone:,
         * matching swiftc 6.4.4; setter-dispatched and observed writes go through place_of_storage and copy in write_memory. */
        if (part) part->storage.copies = false;
        /* A part of `self` stands where its name does, one of another variable where that begins. */
        if (part && part->base && !is_own_self(f, ref->base)) part->loc = base->loc;
        return part;
    }
    LwPlace *p = place_of_accessor(f, e, ref, &st);
    if (!p) return NULL;
    p->base = base;
    p->self = self;
    p->may_init = unset_self || in_own_init(f, ref->base, &st);
    if (ref->subs) p->pattern = tl_of_decl(f->cx, ref->decl);
    return !call || place_indexes(f, call, p) ? p : NULL;
}

static LwPlace *find_var(LwFn *f, const TtExpr *e, IrAccess access) {
    const Dcl *decl = e->as.ref.decl;
    const LwVar *var = lw_var(f, decl);
    if ((var || dcl_is_in_code(decl)) && decl->kind == DCL_VAR && !e->as.ref.direct_storage) {
        DclStorage st;
        if (!storage_of(f, decl, &st)) return NULL;
        if (!st.stored) return find_storage(f, e, &e->as.ref, NULL, access);         /* its accessors are local functions */
        if (st.observed && var && e->lvalue) {
            LwPlace *p = place_new(f, PLACE_ACCESSOR, e->ty);
            p->loc = e->loc;
            p->ref = &e->as.ref;
            p->storage = st;
            p->memory = find_local(f, e, var);
            return p->memory ? p : NULL;
        }
    }
    if (!var && dcl_is_in_code(decl)) return no_place(bug(f, "a variable is used outside its scope"));
    return var ? find_local(f, e, var) : find_storage(f, e, &e->as.ref, NULL, access);
}

static LwPlace *find_part(LwFn *f, const TtExpr *e, const TtExpr *of, PlaceKind kind, IrAccess access) {
    LwPlace *base = NULL;
    if (of->lvalue || stays_where_it_is(f, of)) {
        base = place_find(f, of, access);
    } else {
        LwVal value;
        if (lw_expr(f, of, lw_want(LW_BORROWED), &value)) base = place_of_value(f, value, of->ty);
    }
    if (!base) return NULL;
    LwPlace *p = place_new(f, kind, e->ty);
    p->loc = e->loc;
    p->base = base;
    /* What is not memory is opened or read as everybody expects it, whatever its declaration says. */
    if (can_project_storage(base)) p->pattern = kind == PLACE_UNWRAPPED ? tl_wrapped(f->cx, base->pattern) : base->pattern;
    return p;
}

/* `x?`: decided now. The rest of the chain works on the memory of the value, or is skipped. */
static LwPlace *find_optional_bind(LwFn *f, const TtExpr *e, IrAccess access) {
    LwPlace *whole = place_find(f, e->as.unary, access);
    IrValue *optional = whole ? lw_place_open_at(f, whole, access, e->loc) : NULL;
    const Dcl *some = optional ? case_some(f, e->as.unary->ty) : NULL;
    LwJump *nil = some ? lw_nil_target(f) : NULL;
    if (!nil) return NULL;
    IrBlock *none = branch_on_some(f, optional, some), *here = f->b.block;
    if (none) {
        irb_at(&f->b, none);
        lw_go(f, nil, NULL, 0);
        irb_at(&f->b, here);
    }
    return lw_place_of_addr(f, payload_address(f, optional, some), e->ty);
}

__attribute__((weak)) LwPlace *lw_hole_place(LwFn *f, uint32_t hole) { (void)f; (void)hole; return NULL; }

LwPlace *lw_place_opened(LwFn *f, LwPlace *existential, const Ty *opened) {
    LwPlace *p = place_new(f, PLACE_OPENED, opened);
    p->base = existential;
    return p;
}

static LwPlace *find_hole(LwFn *f, const TtExpr *e) {
    LwVal held;
    LwPlace *opened = lw_hole_place(f, e->as.hole);
    if (opened) return opened;
    if (!lw_hole(f, e->as.hole, &held)) return NULL;
    if (!held.v) return no_place(bug(f, "a placeholder for nothing is used as a place"));
    return held.v->is_addr ? lw_place_of_addr(f, held.v, e->ty) : place_of_value(f, lw_plain(held.v), e->ty);
}

static LwPlace *find(LwFn *f, const TtExpr *e, IrAccess access) {
    LwPlace *p;
    switch (e->kind) {
    case TT_E_VAR: return find_var(f, e, access);
    case TT_E_MEMBER: return find_storage(f, e, &e->as.ref, NULL, access);
    case TT_E_SUBSCRIPT: return find_storage(f, e, &e->as.call.callee, &e->as.call, access);
    case TT_E_PLACEHOLDER: return find_hole(f, e);
    case TT_E_OPT_BIND: return find_optional_bind(f, e, access);
    case TT_E_ELEM:
        p = find_part(f, e, e->as.elem.base, PLACE_TUPLE_PART, access);
        if (!p) return NULL;
        p->index = e->as.elem.index;
        p->pattern = tl_elem(f->cx, p->pattern, p->index);
        return p;
    case TT_E_FORCE: return find_part(f, e, e->as.unary, PLACE_UNWRAPPED, access);
    case TT_E_APPLY_KEYPATH:
        return keypath_place(f, e, access);
    case TT_E_CONVERT:
        if (e->as.convert.how != TT_C_IUO) break;
        p = find_part(f, e, e->as.convert.expr, PLACE_UNWRAPPED, access);
        if (p) p->index = 1;                                 /* the trap says so */
        return p;
    case TT_E_BUILTIN: {
        IrValue *addr;
        if (access != IR_ACCESS_READ || !sv_eq_cstr(e->as.builtin.name, "borrowAt")) break;
        return lw_builtin_borrow_addr(f, e, &addr) ? lw_place_of_addr(f, addr, e->ty) : NULL;
    }
    default: break;
    }
    return no_place(bug(f, "this expression is no place"));
}

/* Handles what lw_expr does for values: position, code that is never reached, a reason for every failure. */
LwPlace *place_find(LwFn *f, const TtExpr *e, IrAccess access) {
    uint32_t mark = one_mark(f->cx);
    const bool reachable = irb_reachable(&f->b);
    SrcLoc outer = f->b.loc;
    f->b.loc = e->loc;
    LwPlace *p = find(f, e, access);
    if (!p && one_clean_since(f->cx, mark)) bug(f, "a place was not found and nobody said why");
    if (!reachable) f->b.block = NULL;
    f->b.loc = outer;
    return one_clean_since(f->cx, mark) ? p : NULL;
}

LwPlace *lw_place(LwFn *f, const TtExpr *e) { return place_find(f, e, IR_ACCESS_MODIFY); }
