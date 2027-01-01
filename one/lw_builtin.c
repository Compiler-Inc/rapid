/*
 * lw_builtin.c: functions of the Builtin module that become ordinary instructions (rows LOWER of builtins.def). What
 * each one becomes was read off the raw SIL of the stock compiler: tests/one/P26/probes/builtins.swift.
 *
 * Arguments that only name a type are not in the tree; the types are in as.builtin.subs.
 */
#include "lw.h"

#define ARG(e, i) ((e)->as.builtin.args[i])

static bool refuse(LwFn *f, const TtExpr *e, OneWhy why, const char *text) {
    return lw_refuse(f, why, ONE_CAP_CLIENT_BODIES, e->loc, "Builtin.%.*s: %s", (int)e->as.builtin.name.len,
                     e->as.builtin.name.ptr, text);
}

static bool shaped(LwFn *f, const TtExpr *e, uint32_t values, uint32_t types) {
    const Substs *subs = e->as.builtin.subs;
    uint32_t given = subs && subs->sig ? subs->sig->param_count : 0;
    if (e->as.builtin.arg_count == values && given >= types) return true;
    return refuse(f, e, ONE_WHY_BUG, "a call with other arguments than expected");
}

/* The element type is always the last type of a call. */
static const Ty *element_arg(const TtExpr *e) {
    const Substs *subs = e->as.builtin.subs;
    return subs->types[subs->sig->param_count - 1];
}

/* One strong reference, or nil: a single word. A class-bound existential with tables is more than that. A BridgeObject
 * counts as one, although it can be a tagged value. */
static bool is_reference(LwFn *f, const Ty *lowered) {
    const Ty *wrapped = ty_wrapped(f->cx, lowered), *ty = wrapped ? wrapped : lowered;
    if (ty_is(ty, TY_BUILTIN) && sv_eq_cstr(ty->as.builtin, "BridgeObject")) return true;
    TlClass is = lw_class(f, ty);
    return is.known && is.single_ref;
}

/* An instruction with one operand or two, and one result. */
static IrValue *make(LwFn *f, IrOp op, IrValue *a, IrValue *b, const IrAttrs *at) {
    IrValue *operands[2] = {a, b};
    const IrInst *i = irb_inst(&f->b, op, operands, b ? 2 : 1, at, NULL, 0);
    return i->result_count ? i->results[0] : NULL;
}

static bool operand(LwFn *f, const TtExpr *arg, LwUse use, IrValue **out) {
    LwVal v;
    if (!lw_expr(f, arg, lw_want(use), &v)) return false;
    *out = v.v;
    if (v.v) return true;
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLIENT_BODIES, arg->loc, "an argument of a Builtin function is empty");
}

static bool two_operands(LwFn *f, const TtExpr *e, IrValue **a, IrValue **b) {
    return operand(f, ARG(e, 0), LW_ANY, a) && operand(f, ARG(e, 1), LW_ANY, b);
}

/* Raw memory is written and read by generic code, for which every type is opaque. Where the exact form of the type
 * differs from that (functions, metatypes), nobody has measured what lies there. */
static const Ty *memory_type(LwFn *f, const TtExpr *e, const Ty *formal) {
    const Ty *lowered = lw_type(f, formal);
    if (lowered == tl_lower(f->cx, formal, tl_opaque())) return lowered;
    refuse(f, e, ONE_WHY_UNKNOWN, "a function or metatype in raw memory");
    return NULL;
}

static IrValue *typed_address(LwFn *f, const TtExpr *e, IrValue *pointer, const Ty *formal) {
    const Ty *ty = memory_type(f, e, formal);
    return ty ? irb_cast(&f->b, IR_POINTER_TO_ADDRESS_OP, pointer, ty) : NULL;
}

static IrValue *pointer_to(LwFn *f, IrValue *addr) { return make(f, IR_ADDRESS_TO_POINTER_OP, addr, NULL, NULL); }

/* `&place` as an address, valid until the scope ends. */
static bool open_place(LwFn *f, const TtExpr *e, const TtExpr *arg, IrValue **addr) {
    if (arg->kind != TT_E_INOUT) return refuse(f, e, ONE_WHY_BUG, "an argument that has to be inout is not");
    LwPlace *place = lw_place(f, arg->as.unary);
    *addr = place ? lw_place_open(f, place, IR_ACCESS_MODIFY) : NULL;
    return *addr != NULL;
}

/* ---- Raw memory ---- */

bool lw_builtin_TAKE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    IrValue *pointer, *addr;
    if (!shaped(f, e, 1, 0) || !operand(f, ARG(e, 0), LW_ANY, &pointer)) return false;
    if (!(addr = typed_address(f, e, pointer, e->ty))) return false;
    if (!lw_class(f, addr->ty).address_only) {
        *out = lw_own(f, irb_load(&f->b, addr, IR_F_TAKE));
    } else if (want.use == LW_INTO) {
        lw_put(f, lw_own(f, addr), want.into);
    } else {                                    /* moved now: the memory may change before the value is used */
        IrValue *temp = lw_temp(f, addr->ty);
        lw_put(f, lw_own(f, addr), temp);
        *out = lw_own(f, temp);
    }
    return true;
}

/* A copy is made now: the memory may change before the value is used. */
static void copy_out(LwFn *f, IrValue *addr, LwWant want, LwVal *out) {
    if (want.use == LW_INTO) lw_put(f, lw_plain(addr), want.into);
    else if (want.use != LW_IGNORE) *out = lw_copy(f, lw_plain(addr));
}

bool lw_builtin_LOAD_RAW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    IrValue *pointer, *addr;
    if (!shaped(f, e, 1, 0) || !operand(f, ARG(e, 0), LW_ANY, &pointer)) return false;
    if (!(addr = typed_address(f, e, pointer, e->ty))) return false;
    copy_out(f, addr, want, out);
    return true;
}

bool lw_builtin_borrow_addr(LwFn *f, const TtExpr *e, IrValue **out) {
    IrValue *pointer, *addr;
    if (!shaped(f, e, 1, 0) || !operand(f, ARG(e, 0), LW_ANY, &pointer)) return false;
    if (!(addr = typed_address(f, e, pointer, e->ty))) return false;
    if (!lw_class(f, addr->ty).known) return refuse(f, e, ONE_WHY_UNKNOWN, "it is not known how a borrowed value is held");
    *out = addr;
    return true;
}

bool lw_builtin_BORROW_AT(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    IrValue *addr;
    if (!lw_builtin_borrow_addr(f, e, &addr)) return false;
    if (!lw_class(f, addr->ty).copyable && (want.use == LW_INTO || want.use == LW_OWNED))
        return refuse(f, e, ONE_WHY_UNKNOWN, "a borrowed noncopyable value cannot be moved or copied");
    *out = lw_finish(f, lw_plain(addr), want);
    return true;
}

static bool value_and_address(LwFn *f, const TtExpr *e, LwVal *value, IrValue **addr) {
    IrValue *pointer;
    if (!shaped(f, e, 2, 0) || !lw_expr(f, ARG(e, 0), lw_want(LW_ANY), value)) return false;
    if (!operand(f, ARG(e, 1), LW_ANY, &pointer)) return false;
    return (*addr = typed_address(f, e, pointer, ARG(e, 0)->ty)) != NULL;
}

bool lw_builtin_INITIALIZE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    LwVal value;
    IrValue *addr;
    if (!value_and_address(f, e, &value, &addr)) return false;
    lw_put(f, value, addr);
    return true;
}

/* Unlike INITIALIZE it destroys what was there. */
bool lw_builtin_STORE_RAW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    LwVal value;
    IrValue *addr;
    if (!value_and_address(f, e, &value, &addr)) return false;
    if (!value.v) return true;
    if (value.v->is_addr && lw_class(f, value.v->ty).address_only) {
        lw_cleanup_off(f, value.cleanup);
        irb_copy_addr(&f->b, value.v, addr, value.cleanup.index ? IR_F_TAKE : 0u);
    } else {
        irb_store(&f->b, lw_forward(f, value), addr, IR_F_ASSIGN);
    }
    return true;
}

/* What is bound matters to an optimizer only. The result is a token that nobody but rebindMemory gets, which makes no
 * code either: any number will do. */
static bool no_code(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwVal ignored;
    for (uint32_t i = 0; i < e->as.builtin.arg_count; i++) {
        if (!lw_expr(f, ARG(e, i), lw_want(LW_IGNORE), &ignored)) return false;
    }
    if (want.use != LW_IGNORE && !ty_is_void(e->ty)) *out = lw_plain(irb_int(&f->b, lw_type(f, e->ty), 0));
    return true;
}
/* The type can be a value, `bindMemory(p, n, type)`. */
bool lw_builtin_BIND_MEMORY(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return shaped(f, e, e->as.builtin.arg_count == 3 ? 3 : 2, 1) && no_code(f, e, want, out);
}
bool lw_builtin_REBIND_MEMORY(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return shaped(f, e, 2, 0) && no_code(f, e, want, out);
}

bool lw_builtin_GEP(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    IrValue *pointer, *n, *addr;
    if (!shaped(f, e, 2, 1) || !two_operands(f, e, &pointer, &n)) return false;
    if (!(addr = typed_address(f, e, pointer, element_arg(e)))) return false;
    *out = lw_plain(pointer_to(f, irb_index_addr(&f->b, addr, n)));
    return true;
}

bool lw_builtin_GEP_RAW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    IrValue *pointer, *n;
    if (!shaped(f, e, 2, 0) || !two_operands(f, e, &pointer, &n)) return false;
    *out = lw_plain(make(f, IR_INDEX_RAW_POINTER_OP, pointer, n, NULL));
    return true;
}

/* ---- Objects with room for elements behind their fields ---- */

/* A class that is written there only names a type: then the types are the class and the element. One that is computed is
 * an argument. */
bool lw_builtin_ALLOC_TAIL(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    const bool named = e->as.builtin.arg_count == 1;
    if (!shaped(f, e, named ? 1 : 2, named ? 2 : 1)) return false;
    if (named && e->as.builtin.subs->types[0] != e->ty) return refuse(f, e, ONE_WHY_BUG, "the result is another class");
    const Ty *element = memory_type(f, e, element_arg(e));
    if (!element) return false;
    IrValue *cls = NULL, *count;
    if (!named && !operand(f, ARG(e, 0), LW_ANY, &cls)) return false;
    if (!operand(f, ARG(e, named ? 0 : 1), LW_ANY, &count)) return false;
    const IrAttrs at = {.ty = lw_type(f, e->ty), .ty2 = element};
    IrValue *object = named ? make(f, IR_ALLOC_REF_OP, count, NULL, &at) : make(f, IR_ALLOC_REF_DYNAMIC_OP, cls, count, &at);
    *out = lw_own(f, object);
    return true;
}

bool lw_builtin_PROJECT_TAIL(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    IrValue *object;
    if (!shaped(f, e, 1, 1) || !operand(f, ARG(e, 0), LW_BORROWED, &object)) return false;
    const Ty *element = memory_type(f, e, element_arg(e));
    if (!element) return false;
    *out = lw_plain(pointer_to(f, make(f, IR_REF_TAIL_ADDR_OP, object, NULL, &(IrAttrs){.ty = element})));
    return true;
}

/* ---- Addresses of variables ---- */

bool lw_builtin_ADDRESSOF(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    IrValue *addr;
    if (!shaped(f, e, 1, 0)) return false;
    LwScope scope = lw_scope(f);
    if (!open_place(f, e, ARG(e, 0), &addr)) return false;
    *out = lw_plain(pointer_to(f, addr));
    lw_end_scope(f, scope);
    return true;
}
bool lw_builtin_ADDRESSOF_U(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return lw_builtin_ADDRESSOF(f, e, want, out);
}

/* The address of a value that is only borrowed. It has one if its type lives in memory. For any other the stock
 * compiler gives the address of a temporary that is gone at once: right only by luck, so refused. */
bool lw_builtin_ADDRESSOF_B(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    if (!shaped(f, e, 1, 0)) return false;
    const TtExpr *arg = ARG(e, 0);
    const Ty *ty = lw_type(f, arg->ty);
    TlClass is = lw_class(f, ty);
    const TlInfo *info = is.known && !is.address_only ? tl_info(f->cx, ty, f->sig) : NULL;
    const bool in_memory = is.known && (is.address_only || (info && info->is.known && info->addressable));
    if (!in_memory) return refuse(f, e, ONE_WHY_UNKNOWN, "the address of a value outside memory");
    IrValue *addr = NULL;
    LwScope scope = lw_scope(f);
    if (arg->kind == TT_E_VAR && arg->as.ref.decl) {
        const LwVar *var = lw_var(f, arg->as.ref.decl);
        if (var && var->addr && var->addr->is_addr) addr = var->addr;
    }
    if (!addr && arg->kind == TT_E_LOAD) {
        LwPlace *place = lw_place(f, arg->as.load.place);
        addr = place ? lw_place_open(f, place, IR_ACCESS_READ) : NULL;
    } else if (!addr && !operand(f, arg, LW_BORROWED, &addr)) {
        return false;
    }
    if (!addr || !addr->is_addr) return refuse(f, e, ONE_WHY_UNKNOWN, "the address of a value outside memory");
    *out = lw_plain(pointer_to(f, addr));
    lw_end_scope(f, scope);
    return true;
}
bool lw_builtin_ADDRESSOF_UB(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return lw_builtin_ADDRESSOF_B(f, e, want, out);
}
bool lw_builtin_ADDRESS_RAW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return lw_builtin_ADDRESSOF_B(f, e, want, out);
}

/* ---- Traps ---- */

/* The text of a message that is a literal, or a property of a StaticString that is one. To evaluate that does nothing.
 * Anything else could have an effect and is evaluated. */
static const StrView *literal_text(LwFn *f, const TtExpr *e) {
    if (e->kind == TT_E_LOAD) e = e->as.load.place;
    if (e->kind == TT_E_MEMBER) {
        e = e->as.ref.base;
        if (!e || !dcl_is_known(f->cx, ty_decl(e->ty), DCL_K_STATIC_STRING)) return NULL;
    }
    return e->kind == TT_E_STRING ? &e->as.lit.text : NULL;
}

static bool ignore(LwFn *f, const TtExpr *arg) {
    LwVal ignored;
    return literal_text(f, arg) || lw_expr(f, arg, lw_want(LW_IGNORE), &ignored);
}

/* The message goes into debug information only. */
bool lw_builtin_CONDFAIL(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    IrValue *flag;
    if (!shaped(f, e, 2, 0) || !operand(f, ARG(e, 0), LW_ANY, &flag) || !ignore(f, ARG(e, 1))) return false;
    const StrView *text = literal_text(f, ARG(e, 1));
    const char *message = "unknown program error";
    if (text) message = one_printf(f->cx->arena, "%.*s", (int)text->len, text->ptr);
    irb_cond_fail(&f->b, flag, message);
    return true;
}

bool lw_builtin_UNREACHABLE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    if (!shaped(f, e, 0, 0)) return false;
    if (irb_reachable(&f->b)) irb_unreachable(&f->b);
    return true;
}
bool lw_builtin_COND_UNREACH(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    return lw_builtin_UNREACHABLE(f, e, want, out);
}

bool lw_builtin_STATIC_REPORT(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    return shaped(f, e, 3, 0) && ignore(f, ARG(e, 0)) && ignore(f, ARG(e, 1)) && ignore(f, ARG(e, 2));
}

bool lw_builtin_GLOBAL_STRING(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    const TtBody *around = lw_function_around(f);
    const TtConstant *c = around ? around->constant : NULL;
    if (!c || c->chain[c->count - 1u] != around->decl || !lw_use_constant(f, c, NULL))
        return refuse(f, e, ONE_WHY_UNSUPPORTED, "only an optimizer can say whether the text is constant");
    *out = lw_plain(irb_string(&f->b, c->text, IR_STR_LOG));      /* what the argument does was done to find the text */
    return true;
}

/* ---- Unique references ---- */

static bool is_unique(LwFn *f, const TtExpr *e, bool native, LwVal *out) {
    IrValue *addr;
    if (!shaped(f, e, 1, 0)) return false;
    LwScope scope = lw_scope(f);
    if (!open_place(f, e, ARG(e, 0), &addr)) return false;
    if (native) addr = irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, addr, ty_builtin(f->cx, "NativeObject"));
    *out = lw_plain(make(f, IR_IS_UNIQUE_OP, addr, NULL, NULL));
    lw_end_scope(f, scope);
    return true;
}
bool lw_builtin_IS_UNIQUE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return is_unique(f, e, false, out);
}
bool lw_builtin_IS_UNIQUE_N(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return is_unique(f, e, true, out);
}
bool lw_builtin_BEGIN_COW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return is_unique(f, e, false, out);
}
bool lw_builtin_BEGIN_COW_N(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return is_unique(f, e, true, out);
}

bool lw_builtin_END_COW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    IrValue *addr;
    if (!shaped(f, e, 1, 0)) return false;
    LwScope scope = lw_scope(f);
    if (!open_place(f, e, ARG(e, 0), &addr)) return false;
    lw_end_scope(f, scope);
    return true;
}

/* ---- Lifetimes ---- */

bool lw_builtin_FIX_LIFETIME(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    LwVal v;
    if (!shaped(f, e, 1, 0) || !lw_expr(f, ARG(e, 0), lw_want(LW_BORROWED), &v)) return false;
    if (v.v) make(f, IR_FIX_LIFETIME_OP, v.v, NULL, NULL);
    return true;
}

/* A value in memory is passed through: the base lives until the end of the scope in any case. */
bool lw_builtin_MARK_DEPEND(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    LwVal value, base;
    if (!shaped(f, e, 2, 0) || !lw_expr(f, ARG(e, 0), lw_want(LW_OWNED), &value)) return false;
    if (!lw_expr(f, ARG(e, 1), lw_want(LW_BORROWED), &base)) return false;
    if (!value.v || value.v->is_addr || !base.v) { *out = value; return true; }
    *out = lw_own(f, make(f, IR_MARK_DEPENDENCE_OP, lw_forward(f, value), base.v, NULL));
    return true;
}

/* A count that nobody owns: the operand stays what it is. */
static bool unbalanced(LwFn *f, const TtExpr *e, IrOp op) {
    IrValue *v;
    if (!shaped(f, e, 1, 0) || !operand(f, ARG(e, 0), LW_BORROWED, &v)) return false;
    if (v->is_addr) return refuse(f, e, ONE_WHY_UNKNOWN, "a count of something that lives in memory");
    make(f, op, v, NULL, NULL);
    return true;
}
bool lw_builtin_RETAIN(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    return unbalanced(f, e, IR_RETAIN_VALUE_OP);
}
bool lw_builtin_RELEASE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    return unbalanced(f, e, IR_RELEASE_VALUE_OP);
}
bool lw_builtin_AUTORELEASE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    return unbalanced(f, e, IR_AUTORELEASE_OP);
}

/* ---- Casts without a check ---- */

/* Memory with the value in it, of which nobody is the owner yet. */
static bool in_memory(LwFn *f, const TtExpr *arg, const Ty *lowered, IrValue **addr) {
    LwVal nothing;
    *addr = lw_temp(f, lowered);
    return lw_expr(f, arg, lw_into(*addr), &nothing);
}

/* Where a side is a type parameter or an existential with tables, the stock compiler asks the runtime for this cast. */
static bool cast_in_memory(LwFn *f, const TtExpr *e, const Ty *from, const Ty *to, LwVal *out) {
    IrValue *source;
    if (!in_memory(f, ARG(e, 0), from, &source)) return false;
    IrValue *target = lw_temp(f, to);
    make(f, IR_UNCONDITIONAL_CAST_OP, source, target, &(IrAttrs){.ty = ARG(e, 0)->ty, .ty2 = e->ty});
    *out = lw_own(f, target);
    return true;
}

static bool cast_ref(LwFn *f, const TtExpr *e, bool may_ask, LwVal *out) {
    LwVal v;
    if (!shaped(f, e, 1, 0)) return false;
    const Ty *from = lw_type(f, ARG(e, 0)->ty), *to = lw_type(f, e->ty);
    if (!lw_class(f, from).known || !lw_class(f, to).known) {
        return refuse(f, e, ONE_WHY_UNKNOWN, "it is not known how a type is held");
    }
    if (!is_reference(f, from) || !is_reference(f, to)) {
        if (may_ask) return cast_in_memory(f, e, from, to, out);
        return refuse(f, e, ONE_WHY_UNKNOWN, "something that is not known to be one reference");
    }
    if (!lw_expr(f, ARG(e, 0), lw_want(LW_OWNED), &v)) return false;
    *out = lw_own(f, irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, lw_forward(f, v), to));
    return true;
}
bool lw_builtin_CAST_REF(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return cast_ref(f, e, true, out);
}
bool lw_builtin_TO_NATIVE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return cast_ref(f, e, false, out);
}
bool lw_builtin_TO_NATIVE_U(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return cast_ref(f, e, false, out);
}
bool lw_builtin_FROM_NATIVE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    return cast_ref(f, e, false, out);
}

/* The same bits as another type. In general through memory: the source stays the owner, the result is a copy. */
bool lw_builtin_REINTERPRET(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwVal v;
    IrValue *source;
    if (!shaped(f, e, 1, 0)) return false;
    const Ty *from = memory_type(f, e, ARG(e, 0)->ty), *to = from ? memory_type(f, e, e->ty) : NULL;
    if (!to) return false;
    TlClass a = lw_class(f, from), b = lw_class(f, to);
    if (!a.known || !b.known) return refuse(f, e, ONE_WHY_UNKNOWN, "it is not known how a type is held");
    if (is_reference(f, from) && is_reference(f, to)) {
        if (!lw_expr(f, ARG(e, 0), lw_want(LW_OWNED), &v)) return false;
        *out = lw_own(f, irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, lw_forward(f, v), to));
        return true;
    }
    if (a.trivial && b.trivial && !a.address_only && !b.address_only) {
        if (!operand(f, ARG(e, 0), LW_ANY, &source)) return false;
        *out = lw_plain(irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, source, to));
        return true;
    }
    if (!in_memory(f, ARG(e, 0), from, &source)) return false;
    lw_own(f, source);
    copy_out(f, irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, source, to), want, out);
    return true;
}

bool lw_builtin_TO_RAW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    IrValue *object;
    if (!shaped(f, e, 1, 0) || !operand(f, ARG(e, 0), LW_BORROWED, &object)) return false;
    if (object->is_addr || !is_reference(f, object->ty)) return refuse(f, e, ONE_WHY_UNKNOWN, "a reference of unknown type");
    *out = lw_plain(make(f, IR_REF_TO_RAW_POINTER_OP, object, NULL, NULL));
    return true;
}

bool lw_builtin_FROM_RAW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    IrValue *pointer;
    if (!shaped(f, e, 1, 0) || !operand(f, ARG(e, 0), LW_ANY, &pointer)) return false;
    const Ty *to = lw_type(f, e->ty);
    if (!is_reference(f, to)) return refuse(f, e, ONE_WHY_UNKNOWN, "a reference of unknown type");
    *out = lw_own(f, irb_copy(&f->b, irb_cast(&f->b, IR_RAW_POINTER_TO_REF_OP, pointer, to)));
    return true;
}

/* `base` keeps alive what the unowned(unsafe) variable refers to. We take a reference of our own, as the stock compiler
 * does without optimization. */
bool lw_builtin_TO_GUARANTEED(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwVal base;
    if (!shaped(f, e, 2, 0) || !lw_expr(f, ARG(e, 0), lw_want(LW_BORROWED), &base)) return false;
    if (ARG(e, 1)->kind != TT_E_INOUT) return refuse(f, e, ONE_WHY_BUG, "an argument that has to be inout is not");
    TtExpr *storage = ARG(e, 1)->as.unary;
    if (!ty_is(storage->ty, TY_REF)) return refuse(f, e, ONE_WHY_BUG, "its variable holds no unowned reference");
    TtExpr *strong = tt_expr(f->cx, TT_E_CONVERT, e->ty, e->loc);       /* what a read of the variable is in a tree */
    strong->as.convert.how = TT_C_LVALUE_REF;
    strong->as.convert.expr = storage;
    return lw_expr(f, strong, want, out);
}

/* ---- Not measured ---- */

static bool not_measured(LwFn *f, const TtExpr *e) {
    return refuse(f, e, ONE_WHY_UNKNOWN, "nobody has measured what it does");
}
bool lw_builtin_emplace_as(LwFn *f, const TtExpr *e, const Ty *slot_ty, LwVal *out) {
    if (!shaped(f, e, 1, 0)) return false;
    const Ty *res_ty = slot_ty ? slot_ty : lw_type(f, e->ty);
    const TlClass held = lw_class(f, res_ty);
    if (!held.known) return refuse(f, e, ONE_WHY_UNKNOWN, "the type of an emplaced value is not known");
    LwVal fn_val;
    if (!lw_expr(f, ARG(e, 0), lw_want(LW_BORROWED), &fn_val)) return false;
    if (!fn_val.v || !ty_is(fn_val.v->ty, TY_LFUNC))
        return refuse(f, e, ONE_WHY_UNKNOWN, "the closure of Builtin.emplace is not a function");
    const IrSig *fsig = fn_val.v->ty->as.lfunc;
    const bool can_throw = fsig->error && !ty_is_never(f->cx, fsig->error->ty);
    IrValue *slot = lw_temp(f, res_ty);
    const Ty *void_ty = ty_tuple(f->cx, NULL, 0);
    (void)irb_builtin(&f->b, "prepareInitialization", NULL, void_ty, &slot, 1);
    IrValue *raw_ptr = pointer_to(f, slot);
    LwCallee callee = {.func = fn_val.v, .sig = fsig, .pattern = tl_exact()};
    LwVal arg = lw_plain(raw_ptr), ignored = lw_plain(NULL);
    if (!lw_apply(f, &callee, &arg, 1, NULL, can_throw, void_ty, lw_want(LW_ANY), &ignored)) return false;
    if (irb_reachable(&f->b)) {
        if (!held.address_only) *out = lw_own(f, irb_load(&f->b, slot, IR_F_TAKE));
        else *out = lw_own(f, slot);
    }
    return true;
}
bool lw_builtin_EMPLACE(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (!shaped(f, e, 1, 0)) return false;
    const Ty *res_ty = lw_type(f, e->ty);
    const TlClass held = lw_class(f, res_ty);
    if (!held.known) return refuse(f, e, ONE_WHY_UNKNOWN, "the type of an emplaced value is not known");
    LwVal fn_val;
    if (!lw_expr(f, ARG(e, 0), lw_want(LW_BORROWED), &fn_val)) return false;
    if (!fn_val.v || !ty_is(fn_val.v->ty, TY_LFUNC))
        return refuse(f, e, ONE_WHY_UNKNOWN, "the closure of Builtin.emplace is not a function");
    const IrSig *fsig = fn_val.v->ty->as.lfunc;
    const bool can_throw = fsig->error && !ty_is_never(f->cx, fsig->error->ty);
    const bool direct_into = !can_throw && want.use == LW_INTO && want.into && want.into->is_addr && held.address_only;
    IrValue *slot = direct_into ? want.into : lw_temp(f, res_ty);
    const Ty *void_ty = ty_tuple(f->cx, NULL, 0);
    (void)irb_builtin(&f->b, "prepareInitialization", NULL, void_ty, &slot, 1);
    IrValue *raw_ptr = pointer_to(f, slot);
    LwCallee callee = {.func = fn_val.v, .sig = fsig, .pattern = tl_exact()};
    LwVal arg = lw_plain(raw_ptr), ignored = lw_plain(NULL);
    if (!lw_apply(f, &callee, &arg, 1, NULL, can_throw, void_ty, lw_want(LW_ANY), &ignored)) return false;
    if (!direct_into && irb_reachable(&f->b)) {
        if (!held.address_only) *out = lw_own(f, irb_load(&f->b, slot, IR_F_TAKE));
        else if (want.use == LW_INTO && want.into) lw_put(f, lw_own(f, slot), want.into);
        else *out = lw_own(f, slot);
    }
    return true;
}
bool lw_builtin_MAKE_BORROW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    return not_measured(f, e);
}
bool lw_builtin_DEREF_BORROW(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want; (void)out;
    return not_measured(f, e);
}
