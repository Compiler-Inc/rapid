/*
 * ir_build.c: makes instructions. What an op needs and gives comes from ir_ops.def; this file adds the types.
 */
#include "ir_priv.h"
#include "one_abi.h"

/* ---- Where the type of the results comes from ---- */

typedef enum Rule {
    RULE_NONE = 0,       /* no result, or one with a case of its own in result_type */
    RULE_OPERAND,        /* as operand 0 */
    RULE_T, RULE_U,
    RULE_SIG,            /* a function of type P */
    RULE_MEMBER,         /* member D of operand 0 */
    RULE_REFERENT,       /* what the unowned reference stands for */
    RULE_GLOBAL,
    RULE_THICK, RULE_OBJC,        /* metatype T with that representation, if it has none yet */
    RULE_META_AS_OPERAND,
    RULE_INT1, RULE_INT64, RULE_WORD, RULE_POINTER, RULE_TOKEN, RULE_EXECUTOR, RULE_CONTINUATION,
} Rule;

static const uint8_t rules[IR_OP_COUNT] = {
    [IR_ALLOC_STACK_OP] = RULE_T, [IR_ALLOC_BOX_OP] = RULE_U, [IR_PROJECT_BOX_OP] = RULE_T,
    [IR_ALLOC_REF_OP] = RULE_T, [IR_ALLOC_REF_DYNAMIC_OP] = RULE_T, [IR_LOAD_OP] = RULE_OPERAND,
    [IR_LOAD_BORROW_OP] = RULE_OPERAND, [IR_STORE_BORROW_OP] = RULE_OPERAND, [IR_CHECK_NONCOPYABLE_OP] = RULE_OPERAND,
    [IR_UNCHECKED_OWNERSHIP_OP] = RULE_OPERAND, [IR_DROP_DEINIT_OP] = RULE_OPERAND, [IR_REF_TO_UNOWNED_OP] = RULE_T,
    [IR_COPY_UNOWNED_OP] = RULE_REFERENT, [IR_ENUM_DATA_ADDR_OP] = RULE_MEMBER, [IR_VALUE_CAST_OP] = RULE_T,
    [IR_MARK_UNINIT_OP] = RULE_OPERAND, [IR_BEGIN_ACCESS_OP] = RULE_OPERAND,
    [IR_INIT_FLAG_GET_OP] = RULE_INT1, [IR_INDEX_ADDR_OP] = RULE_OPERAND, [IR_INDEX_RAW_POINTER_OP] = RULE_OPERAND,
    [IR_COPY_VALUE_OP] = RULE_OPERAND, [IR_BEGIN_BORROW_OP] = RULE_OPERAND, [IR_MOVE_VALUE_OP] = RULE_OPERAND,
    [IR_MARK_DEPENDENCE_OP] = RULE_OPERAND, [IR_IS_UNIQUE_OP] = RULE_INT1, [IR_UNMANAGED_TO_REF_OP] = RULE_T,
    [IR_REF_TO_UNMANAGED_OP] = RULE_T, [IR_INTEGER_LITERAL_OP] = RULE_T, [IR_FLOAT_LITERAL_OP] = RULE_T,
    [IR_STRING_LITERAL_OP] = RULE_POINTER, [IR_GLOBAL_ADDR_OP] = RULE_GLOBAL, [IR_GLOBAL_INIT_ADDR_OP] = RULE_GLOBAL,
    [IR_VALUE_METATYPE_OP] = RULE_THICK, [IR_EXISTENTIAL_METATYPE_OP] = RULE_THICK, [IR_OBJC_CLASS_OP] = RULE_OBJC,
    [IR_OBJC_SELECTOR_OP] = RULE_POINTER, [IR_UNDEF_OP] = RULE_T,
    [IR_STRUCT_OP] = RULE_T, [IR_STRUCT_EXTRACT_OP] = RULE_MEMBER, [IR_STRUCT_ELEMENT_ADDR_OP] = RULE_MEMBER,
    [IR_TUPLE_OP] = RULE_T, [IR_ENUM_OP] = RULE_T, [IR_INIT_ENUM_DATA_ADDR_OP] = RULE_MEMBER,
    [IR_TAKE_ENUM_DATA_ADDR_OP] = RULE_MEMBER, [IR_UNCHECKED_ENUM_DATA_OP] = RULE_MEMBER,
    [IR_SELECT_ENUM_OP] = RULE_T, [IR_SELECT_ENUM_ADDR_OP] = RULE_T, [IR_REF_ELEMENT_ADDR_OP] = RULE_MEMBER,
    [IR_REF_TAIL_ADDR_OP] = RULE_T, [IR_PROJECT_ENUM_BOX_OP] = RULE_MEMBER,
    [IR_PARTIAL_APPLY_OP] = RULE_SIG, [IR_THIN_TO_THICK_OP] = RULE_SIG, [IR_CONVERT_FUNCTION_OP] = RULE_SIG,
    [IR_CONVERT_ESCAPE_OP] = RULE_SIG, [IR_CLASS_METHOD_OP] = RULE_SIG, [IR_SUPER_METHOD_OP] = RULE_SIG,
    [IR_OBJC_METHOD_OP] = RULE_SIG, [IR_OBJC_SUPER_METHOD_OP] = RULE_SIG, [IR_WITNESS_METHOD_OP] = RULE_SIG,
    [IR_DESTROY_NOT_ESCAPED_OP] = RULE_INT1,
    [IR_INIT_EXISTENTIAL_ADDR_OP] = RULE_U, [IR_OPEN_EXISTENTIAL_ADDR_OP] = RULE_T,
    [IR_INIT_EXISTENTIAL_REF_OP] = RULE_T, [IR_OPEN_EXISTENTIAL_REF_OP] = RULE_T,
    [IR_INIT_EXISTENTIAL_META_OP] = RULE_META_AS_OPERAND, [IR_OPEN_EXISTENTIAL_META_OP] = RULE_META_AS_OPERAND,
    [IR_ALLOC_ERROR_BOX_OP] = RULE_T, [IR_PROJECT_ERROR_BOX_OP] = RULE_T, [IR_OPEN_ERROR_BOX_OP] = RULE_T,
    [IR_UPCAST_OP] = RULE_T, [IR_UNCHECKED_REF_CAST_OP] = RULE_T, [IR_UNCHECKED_ADDR_CAST_OP] = RULE_T,
    [IR_UNCHECKED_BITCAST_OP] = RULE_T, [IR_ADDRESS_TO_POINTER_OP] = RULE_POINTER, [IR_POINTER_TO_ADDRESS_OP] = RULE_T,
    [IR_REF_TO_RAW_POINTER_OP] = RULE_POINTER, [IR_RAW_POINTER_TO_REF_OP] = RULE_T,
    [IR_METATYPE_TO_OBJECT_OP] = RULE_T, [IR_THICK_TO_OBJC_META_OP] = RULE_OBJC,
    [IR_OBJC_TO_THICK_META_OP] = RULE_THICK,
    [IR_PROJECT_BLOCK_STORAGE_OP] = RULE_T, [IR_INIT_BLOCK_STORAGE_OP] = RULE_SIG, [IR_COPY_BLOCK_OP] = RULE_OPERAND,
    [IR_KEYPATH_OP] = RULE_T, [IR_PACK_LENGTH_OP] = RULE_WORD, [IR_TYPE_VALUE_OP] = RULE_INT64,
    [IR_ALLOC_PACK_OP] = RULE_T,
    [IR_PACK_ELEMENT_GET_OP] = RULE_T, [IR_TUPLE_PACK_ELEMENT_ADDR_OP] = RULE_T,
    [IR_EXTRACT_EXECUTOR_OP] = RULE_EXECUTOR, [IR_GET_CONTINUATION_OP] = RULE_CONTINUATION,
    [IR_START_ASYNC_LET_OP] = RULE_TOKEN, [IR_HAS_SYSTEM_VERSION_OP] = RULE_INT1,
};

/* ---- One instruction being made ---- */

typedef struct Make {
    IrB *b;
    OneCx *cx;
    IrOp op;
    IrValue *const *v;
    uint32_t n, own;                 /* all operands; those that are not for successors */
    const IrAttrs *at;
    const IrSig *callee;             /* of apply and the like, with its parameters replaced */
    const char *results;             /* the letters, those of builtins.def for `builtin` */
    const Ty *const *given;          /* result_types */
    uint32_t given_count;
    bool ok;
} Make;

static bool refuse(Make *k, OneWhy why, const char *what) {
    if (k->ok) one_refuse(k->cx, ONE_LOWER, why, ONE_CAP_BASE, k->b->loc, "%s: %s", ir_op_info[k->op].name, what);
    k->ok = false;
    return false;
}
static bool bug(Make *k, const char *what) { return refuse(k, ONE_WHY_BUG, what); }

static const GenSig *generics_of(const Make *k) { return k->b->f->generics; }

static bool is_trivial(Make *k, const Ty *ty) {
    TlClass c = tl_class(k->cx, ty, generics_of(k));
    if (!c.known) return refuse(k, ONE_WHY_UNKNOWN, "it is not known whether a type is trivial");
    return c.trivial;
}

static IrOwn own_of_conv(IrConv c) {
    switch (c) {
    case IR_IN_OWNED: case IR_OUT_OWNED: case IR_OUT_AUTORELEASED: return IR_OWNED;
    case IR_IN_GUARANTEED: case IR_OUT_GUARANTEED: return IR_GUARANTEED;
    case IR_OUT_UNOWNED: return IR_UNOWNED;
    default: return IR_NONE;
    }
}

/* ---- Checking operands ---- */

static bool fits_letter(char letter, const IrValue *v) {
    switch (letter) {
    case 'a': return v->is_addr;
    case 'o': return !v->is_addr && (v->own == IR_OWNED || v->own == IR_NONE);
    case 'g': return !v->is_addr && v->own != IR_UNOWNED;
    case 't': return !v->is_addr && v->own == IR_NONE;
    case 'v': case 'f': return !v->is_addr;
    default: return true;
    }
}

static bool check_letters(Make *k, const char *letters) {
    uint32_t i = 0;
    for (const char *l = letters; *l; l++) {
        if (l[1] == '*') {
            for (; i < k->own; i++) if (!fits_letter(*l, k->v[i])) return bug(k, "an operand of the wrong kind");
            return true;
        }
        if (i < k->own && !fits_letter(*l, k->v[i])) return bug(k, "an operand of the wrong kind");
        i++;
        if (l[1] == '?') l++;
    }
    return true;
}

static bool check_argument(Make *k, const IrValue *v, const Ty *ty, IrConv conv) {
    if (v->is_addr != (ir_conv_is_addr(conv) || ir_conv_is_direct_addr(conv)))
        return bug(k, "an address and an object are mixed up in the arguments");
    if (v->ty != ty && !ir_same_behind(k->cx, ty, v->ty))
        return bug(k, "an argument has another type than the parameter");
    bool fits = conv == IR_IN_OWNED || conv == IR_OUT_OWNED || conv == IR_OUT_AUTORELEASED ? v->own <= IR_OWNED
              : conv == IR_IN_TRIVIAL || conv == IR_OUT_TRIVIAL || conv == IR_OUT_INNER_POINTER || ir_conv_is_direct_addr(conv) ? v->own == IR_NONE
              : conv == IR_OUT_UNOWNED || v->own != IR_UNOWNED;
    return fits || bug(k, "an argument has the wrong ownership");
}

/* The signature of operand `at`, which is a function, with the parameters replaced by S. */
static const IrSig *callee_sig(Make *k, uint32_t at) {
    const Ty *ty = k->v[at]->ty;
    if (k->v[at]->is_addr || !ty_is(ty, TY_LFUNC)) { bug(k, "what is called is not a function"); return NULL; }
    const IrSig *sig = ir_sig_subst(k->cx, ty->as.lfunc, k->at->subs, generics_of(k));
    if (!sig) k->ok = false;         /* refused there */
    return sig;
}

/* A variadic C function is called with a signature of its own, with a parameter for each extra argument. */
static const IrSig *variadic_sig(Make *k, const IrSig *declared) {
    const IrSig *sig = k->at->sig;
    if (!declared || !sig) return declared;
    bool fits = declared->foreign && declared->foreign->variadic && !sig->generics && sig->rep == declared->rep &&
                sig->param_count >= declared->param_count;
    for (uint32_t i = 0; fits && i < declared->param_count; i++) fits = sig->params[i].ty == declared->params[i].ty;
    if (!fits) bug(k, "its own signature is only for a variadic C function");
    return fits ? sig : NULL;
}

static bool check_call(Make *k) {
    const IrSig *sig = k->callee = variadic_sig(k, callee_sig(k, 0));
    if (!sig) return false;
    if ((k->op == IR_BEGIN_APPLY_OP) != (sig->coro != IR_CORO_NONE)) {
        return bug(k, "begin_apply is for coroutines, and only for them");
    }
    if (k->op == IR_TRY_APPLY_OP && !sig->error) return bug(k, "the function does not throw");
    if (sig->async != ((k->at->flags & IR_F_AWAIT) != 0)) return bug(k, "the flag await and the signature disagree");
    bool may_throw = sig->error && !(k->at->flags & IR_F_NOTHROW);
    if (k->op == IR_APPLY_OP && may_throw) return bug(k, "a call that can throw needs a block for the error");
    uint32_t i = 1;
    if (k->own - 1 != ir_sig_first_param(sig) + sig->param_count) return bug(k, "wrong number of arguments");
    for (uint32_t r = 0; r < sig->result_count; r++) {
        if (!ir_conv_is_addr(sig->results[r].conv)) continue;
        if (!check_argument(k, k->v[i++], sig->results[r].ty, sig->results[r].conv)) return false;
    }
    if (ir_sig_error_addr(sig) && !check_argument(k, k->v[i++], sig->error->ty, sig->error->conv)) return false;
    for (uint32_t p = 0; p < sig->param_count; p++) {
        if (!check_argument(k, k->v[i++], sig->params[p].ty, sig->params[p].conv)) return false;
    }
    return true;
}

/* ---- What goes back to the caller ---- */

static bool check_direct_results(Make *k) {
    const IrSig *sig = k->b->f->sig;
    uint32_t n = 0;
    if (k->own != sig->result_count - ir_sig_indirect_results(sig)) return bug(k, "one operand for each direct result");
    for (uint32_t r = 0; r < sig->result_count; r++) {
        const IrSlotTy *s = &sig->results[r];
        if (ir_conv_is_addr(s->conv)) continue;
        if (!check_argument(k, k->v[n++], s->ty, s->conv)) return false;
    }
    return true;
}
static bool check_yields(Make *k) {
    const IrSig *sig = k->b->f->sig;
    if (k->own != sig->yield_count) return bug(k, "one operand for each yield of the signature");
    for (uint32_t i = 0; i < k->own; i++) {
        if (!check_argument(k, k->v[i], sig->yields[i].ty, sig->yields[i].conv)) return false;
    }
    return true;
}
static bool check_throw(Make *k) {
    const IrSig *sig = k->b->f->sig;
    if (!sig->error) return bug(k, "the function does not throw");
    if ((k->own == 0) != ir_sig_error_addr(sig)) return bug(k, "the error goes to memory or is an operand, not both");
    return !k->own || check_argument(k, k->v[0], sig->error->ty, sig->error->conv);
}

static bool check_captures(Make *k) {
    const IrSig *sig = callee_sig(k, 0);
    if (!sig) return false;
    if (k->at->sig->erased_iso != ((k->at->flags & IR_F_ISOLATED_ANY) != 0)) {
        return bug(k, "the flag isolated_any and the signature disagree");
    }
    uint32_t first = k->at->sig->erased_iso ? 2 : 1;
    if (k->n < first || k->n - first > sig->param_count) return bug(k, "wrong number of captures");
    uint32_t param = sig->param_count - (k->n - first);
    for (uint32_t i = first; i < k->n; i++, param++) {
        const IrSlotTy *p = &sig->params[param];
        if (k->v[i]->is_addr != ir_conv_is_addr(p->conv)) return bug(k, "an address or an object is captured wrongly");
        if (k->v[i]->ty != p->ty) return bug(k, "a capture has another type than the parameter");
        bool fits = k->v[i]->own <= IR_OWNED || (k->v[i]->own == IR_GUARANTEED && k->at->flags & IR_F_ON_STACK);
        if (!fits) return bug(k, "a capture has to be owned, unless the closure is on the stack");
    }
    return true;
}

static bool check_operands(Make *k) {
    const IrOpNeed *need = ir_op_need(k->op);
    if (k->own < need->min_operands || k->own > need->max_operands) return bug(k, "wrong number of operands");
    for (uint32_t i = 0; i < k->n; i++) if (!k->v[i]) return bug(k, "an operand is missing");
    switch (k->op) {
    case IR_APPLY_OP: case IR_TRY_APPLY_OP: case IR_BEGIN_APPLY_OP:
        return check_call(k);
    case IR_PARTIAL_APPLY_OP: return check_captures(k);
    case IR_RETURN_OP: return check_direct_results(k);
    case IR_YIELD_OP: return check_yields(k);
    case IR_THROW_OP: return check_throw(k);
    case IR_BUILTIN_OP: {
        const char *letters = ir_builtins[ir_find_builtin(k->at->text)].operands;
        if (letters[0] == '?') return true;                 /* not measured: lowering and verifier refuse it */
        return strlen(letters) == k->own ? check_letters(k, letters) : bug(k, "wrong number of operands");
    }
    case IR_END_BORROW_OP:                                  /* the address of store_borrow, too */
        if (k->v[0]->def && k->v[0]->def->op == IR_STORE_BORROW_OP) return true;
        if (k->v[0]->own == IR_OWNED) return bug(k, "an owned value is not a borrow");
        break;
    case IR_STORE_OP: case IR_ASSIGN_OP: case IR_COPY_ADDR_OP: case IR_STORE_BORROW_OP:
        if (k->v[0]->ty == k->v[1]->ty) break;
        return bug(k, "the value and the memory have different types");
    case IR_ALLOC_REF_OP: case IR_ALLOC_REF_DYNAMIC_OP:
        if ((k->at->ty2 != NULL) != (k->n > need->min_operands)) return bug(k, "a tail needs a type and a length");
        break;
    case IR_WITNESS_METHOD_OP:
        if (k->at->conf_count != 1) return bug(k, "exactly one conformance is needed");
        break;
    case IR_SELECT_ENUM_OP: case IR_SELECT_ENUM_ADDR_OP:
        if (k->at->case_count != k->n - 1) return bug(k, "one operand for each case is needed");
        break;
    default:
        break;
    }
    return check_letters(k, ir_op_info[k->op].operands);
}

/* ---- Checking attributes ---- */

static uint32_t attrs_present(const IrAttrs *at) {
    uint32_t m = 0;
    if (at->ty) m |= IR_ATTR('T');
    if (at->ty2) m |= IR_ATTR('U');
    if (at->decl) m |= IR_ATTR('D');
    if (at->subs) m |= IR_ATTR('S');
    if (at->conf_count) m |= IR_ATTR('C');
    if (at->func) m |= IR_ATTR('F');
    if (at->func2) m |= IR_ATTR('H');
    if (at->global) m |= IR_ATTR('G');
    if (at->index) m |= IR_ATTR('I');
    if (at->text.len) m |= IR_ATTR('X');
    if (at->number) m |= IR_ATTR('N');
    if (at->flags & ~(uint32_t)IR_F_IMPLICIT) m |= IR_ATTR('L');
    if (at->succ_count) m |= IR_ATTR('B');
    if (at->case_count) m |= IR_ATTR('K');
    if (at->sig) m |= IR_ATTR('P');
    return m;
}

/* Also finds out how many operands are the instruction's own. */
static bool check_successors(Make *k, const IrOpNeed *need) {
    const IrAttrs *at = k->at;
    k->own = at->succ_count ? at->succs[0].first : k->n;
    if (k->own > k->n) return bug(k, "operands of successors not in their order");
    if (at->succ_count < need->min_succs || at->succ_count > need->max_succs) {
        return bug(k, "wrong number of successors");
    }
    if (need->max_succs == UINT32_MAX && at->case_count != at->succ_count) {
        return bug(k, "one successor for each case is needed");
    }
    uint32_t next = k->own;
    for (uint32_t i = 0; i < at->succ_count; i++) {
        const IrSucc *s = &at->succs[i];
        if (!s->block) return bug(k, "a successor is missing");
        if (s->first != next || s->count > k->n - next) return bug(k, "operands of successors not in their order");
        next += s->count;
    }
    return next == k->n || bug(k, "operands behind those of the last successor");
}

/* The digits of an integer literal: the text form and the emitter both rely on them. */
static bool is_decimal(StrView s) {
    uint32_t i = s.len && s.ptr[0] == '-' ? 1 : 0;
    if (i == s.len) return false;
    for (; i < s.len; i++) if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
    return true;
}

/* How many names the number of these ops can have; UINT64_MAX: any number. */
static uint64_t number_end(IrOp op) {
    switch (op) {
    case IR_BEGIN_ACCESS_OP: return IR_ACCESS_DEINIT + 1;
    case IR_MARK_UNINIT_OP: return IR_UNINIT_OUT + 1;
    case IR_CHECKED_CAST_ADDR_BR_OP: return IR_CAST_COPY + 1;
    case IR_STRING_LITERAL_OP: return IR_STR_BYTES + 1;
    case IR_METATYPE_OP: return TY_META_OBJC + 1;
    case IR_DESTROY_NOT_ESCAPED_OP: return 2;                /* a block or not */
    case IR_UNCHECKED_OWNERSHIP_OP: return IR_UNOWNED + 1;
    case IR_CHECK_NONCOPYABLE_OP: return IR_MOVE_INIT + 1;
    default: return UINT64_MAX;
    }
}

/* `load` and `store` have exactly one way, and trivial is the one of trivial types. A value without an owner, as an
 * enum without payload, may be stored as a trivial one whatever its type. */
static bool check_way(Make *k) {
    if (k->op != IR_LOAD_OP && k->op != IR_STORE_OP) return true;
    uint32_t way = k->at->flags & ~(uint32_t)IR_F_IMPLICIT;
    if (!way || (way & (way - 1))) return bug(k, "exactly one of its flags is needed");
    if (!k->n || !k->v[0]) return true;                      /* refused with the operands */
    bool trivial = is_trivial(k, k->v[0]->ty);
    if (!k->ok) return false;
    if (trivial == (way == IR_F_TRIVIAL)) return true;
    if (k->op == IR_STORE_OP && way == IR_F_TRIVIAL && k->v[0]->own == IR_NONE) return true;
    return bug(k, "the flag trivial and the type disagree");
}

static bool check_attributes(Make *k) {
    const IrOpNeed *need = ir_op_need(k->op);
    const IrAttrs *at = k->at;
    uint32_t present = attrs_present(at);
    if (present & ~need->allowed) return bug(k, "an attribute that this instruction does not have");
    if (need->required & ~present) return bug(k, "an attribute is missing");
    if (at->flags & ~need->flags) return bug(k, "a flag that this instruction does not have");
    if (at->number >= number_end(k->op)) return bug(k, "a number out of range");
    if (k->op == IR_INTEGER_LITERAL_OP && !is_decimal(at->text)) return bug(k, "the text is not a number");
    if (k->op == IR_METATYPE_OP && at->number == TY_META_NONE) return bug(k, "a metatype without representation");
    if (k->op == IR_ALLOC_BOX_OP && at->ty2 != ty_builtin(k->cx, "NativeObject")) {
        return bug(k, "a box of unknown kind");
    }
    if (k->op == IR_BUILTIN_OP) {
        IrBuiltin row = ir_find_builtin(at->text);
        if (!row) return refuse(k, ONE_WHY_UNKNOWN, "a Builtin function without a row in builtins.def");
        if (ir_builtins[row].who == IR_BI_LOWER) return bug(k, "a Builtin function that lowering has to replace");
    }
    return check_way(k) && check_successors(k, need);
}

/* ---- Types of results ---- */

/* Boxes of indirect cases have the type of all boxes; the payload is reached with project_enum_box. */
static bool is_boxed_payload(const Make *k, const Dcl *d) {
    if (d->kind != DCL_CASE || k->op == IR_PROJECT_ENUM_BOX_OP) return false;
    return ((d->flags | (d->parent ? d->parent->flags : 0)) & DCL_F_INDIRECT) != 0;
}

/* As declared. Several parts make a tuple. NULL: not known, or a case without payload. */
static const Ty *declared_payload(OneCx *cx, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count) || !count) return NULL;
    TyElem *elems = ONE_NEW_N(cx->scratch, TyElem, count);
    for (uint32_t i = 0; i < count; i++) elems[i] = (TyElem){.label = params[i].label, .type = params[i].type};
    return count == 1 ? elems[0].type : ty_tuple(cx, elems, count);
}

/* The formal type of a member of `base`, and the pattern it is stored with. The type of a case is that of the function
 * which makes it, so its payload has a pattern of its own. NULL: not known. */
static const Ty *formal_member(Make *k, const Ty *base, const Dcl *d, TlPattern *pattern) {
    OneCx *cx = k->cx;
    const GenSig *in = generics_of(k);
    if (d->kind != DCL_CASE) {
        *pattern = tl_of_decl(cx, d);
        return ty_of_member(cx, base, d, in);
    }
    const Ty *payload = declared_payload(cx, d);
    const GenSig *sig;
    if (!payload || !d->parent || !dcl_sig(cx, d->parent, &sig)) return NULL;
    *pattern = (TlPattern){.orig = payload, .sig = sig};
    return ty_subst(cx, payload, ty_nominal_substs(cx, base, in), in);      /* no Substs: not generic */
}

static const Ty *member_type(Make *k, const Ty *base, const Dcl *d) {
    if (is_boxed_payload(k, d)) return ty_builtin(k->cx, "NativeObject");
    OneCx *cx = k->cx;
    const GenSig *in = generics_of(k);
    uint64_t *known = ir_map_at(cx->arena, &k->b->m->names->members, base, d, in);
    if (*known) return (const Ty *)(uintptr_t)*known;
    TlPattern pattern;
    const Ty *formal = formal_member(k, base, d, &pattern);
    if (!ty_known(formal)) return NULL;
    const Ty *ty = tl_lower(cx, formal, pattern);
    DclStorage st;
    if (d->kind == DCL_VAR && ty && ty->kind != TY_REF) {
        if (!dcl_storage(cx, d, &st)) return NULL;
        if (st.is_ref) ty = ty_ref(cx, st.ref, ty);
    }
    if (!ty_known(ty)) return NULL;
    *ir_map_at(cx->arena, &k->b->m->names->members, base, d, in) = (uint64_t)(uintptr_t)ty;
    return ty;
}

/* ---- Checking the members that an instruction names ---- */

static bool is_class_like(const Dcl *d) { return d->kind == DCL_CLASS || d->kind == DCL_ACTOR; }

static bool check_member(Make *k, const Ty *base) {
    const Dcl *type = ty_decl(base), *owner = dcl_nominal(k->cx, k->at->decl);
    if (!type || !owner) return bug(k, "the member of something that has none");
    /* An instance of a subclass has the member as well: `upcast` is not asked for here. */
    if (type == owner || (is_class_like(type) && is_class_like(owner))) return true;
    return bug(k, "the member of another type");
}

static bool check_enum(Make *k) {
    if (!check_member(k, k->at->ty)) return false;
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(k->cx, k->at->decl, &params, &count)) {
        return refuse(k, ONE_WHY_UNKNOWN, "the payload of a case is not known");
    }
    if ((count > 0) != (k->own == 1)) return bug(k, "the payload of a case is missing or too much");
    if (!k->own) return true;
    const Ty *payload = member_type(k, k->at->ty, k->at->decl);
    if (!payload || payload == k->v[0]->ty) return true;
    return bug(k, "the payload of a case has another type");
}

static bool check_struct(Make *k) {
    const Ty *const *parts;
    uint32_t count;
    if (!ty_decl(k->at->ty)) return bug(k, "a struct instruction for something else");
    if (!tl_parts(k->cx, k->at->ty, generics_of(k), &parts, &count)) return true;      /* the verifier knows more */
    if (count != k->own) return bug(k, "one operand for each stored property is needed");
    for (uint32_t i = 0; i < count; i++) {
        if (parts[i] != k->v[i]->ty) return bug(k, "a stored property has another type");
    }
    return true;
}

static bool check_members(Make *k) {
    switch (k->op) {
    case IR_STRUCT_OP: return check_struct(k);
    case IR_ENUM_OP: return check_enum(k);
    case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_ELEMENT_ADDR_OP: case IR_REF_ELEMENT_ADDR_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP: case IR_INJECT_ENUM_ADDR_OP: case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_ENUM_DATA_ADDR_OP: case IR_UNCHECKED_ENUM_DATA_OP: case IR_PROJECT_ENUM_BOX_OP:
        return check_member(k, k->v[0]->ty);
    default: return true;
    }
}

static const Ty *with_rep(Make *k, const Ty *metatype, TyMetaRep rep) {
    if (metatype->kind != TY_METATYPE && metatype->kind != TY_EXIST_META) {
        bug(k, "the type is not a metatype");
        return NULL;
    }
    return metatype->meta == TY_META_NONE ? ty_metatype_as(k->cx, metatype, rep) : metatype;
}

const Ty *ir_isolation_type(OneCx *cx) {
    const Dcl *actor = dcl_known(cx, DCL_K_ACTOR);
    return actor ? ty_optional(cx, ty_exist(cx, &actor, 1, NULL, true, NULL, 0)) : NULL;
}

static const Ty *tuple_part(Make *k, uint32_t index) {
    const Ty *t = k->v[0]->ty;
    if (!ty_is(t, TY_TUPLE) || index >= t->as.tuple.count) {
        bug(k, "the tuple has no such element");
        return NULL;
    }
    return t->as.tuple.elems[index].type;
}

static const Ty *rule_type(Make *k, Rule rule) {
    OneCx *cx = k->cx;
    const IrAttrs *at = k->at;
    switch (rule) {
    case RULE_OPERAND: return k->v[0]->ty;
    case RULE_T: return at->ty;
    case RULE_U: return at->ty2;
    case RULE_SIG: return ty_lfunc(cx, at->sig);
    case RULE_MEMBER: return member_type(k, k->v[0]->ty, at->decl);
    case RULE_REFERENT:
        if (k->v[0]->ty->kind == TY_REF) return k->v[0]->ty->as.ref.type;
        bug(k, "the operand is not an unowned reference");
        return NULL;
    case RULE_GLOBAL: return at->global->ty;
    case RULE_THICK: return with_rep(k, at->ty, TY_META_THICK);
    case RULE_OBJC: return with_rep(k, at->ty, TY_META_OBJC);
    case RULE_META_AS_OPERAND: return with_rep(k, at->ty, k->v[0]->ty->meta);
    case RULE_INT1: return ty_builtin(cx, "Int1");
    case RULE_INT64: return ty_builtin(cx, "Int64");
    case RULE_WORD: return ty_builtin(cx, "Word");
    case RULE_POINTER: return ty_builtin(cx, "RawPointer");
    case RULE_TOKEN: return ty_builtin(cx, "SILToken");
    case RULE_EXECUTOR: return ty_builtin(cx, "Executor");
    case RULE_CONTINUATION: return ty_builtin(cx, "RawUnsafeContinuation");
    case RULE_NONE: break;
    }
    return NULL;
}

/* The one result of an op that has exactly one. */
static const Ty *result_type(Make *k) {
    switch (k->op) {
    case IR_LOAD_REF_OP:
        if (ty_is(k->v[0]->ty, TY_REF)) return k->v[0]->ty->as.ref.type;
        bug(k, "the memory does not hold a weak or unowned reference");
        return NULL;
    case IR_FUNCTION_REF_OP: return ty_lfunc(k->cx, k->at->func->sig);
    case IR_METATYPE_OP: return ty_metatype_as(k->cx, k->at->ty, (TyMetaRep)k->at->number);
    case IR_TUPLE_EXTRACT_OP: case IR_TUPLE_ELEMENT_ADDR_OP: return tuple_part(k, k->at->index);
    case IR_FUNC_ISOLATION_OP: return ir_isolation_type(k->cx);
    case IR_UNCONDITIONAL_CAST_REF_OP: return tl_lower(k->cx, k->at->ty2, tl_exact());
    default: return rule_type(k, (Rule)rules[k->op]);
    }
}

/* ---- Ownership of results ---- */

/* An aggregate has the ownership of its parts, and those must agree. Values without ownership do not count. */
static IrOwn forwarded(Make *k) {
    IrOwn own = IR_NONE;
    for (uint32_t i = 0; i < k->n && (i == 0 || k->op != IR_MARK_DEPENDENCE_OP); i++) {
        if (k->v[i]->own == IR_NONE) continue;
        if (own != IR_NONE && own != k->v[i]->own) bug(k, "owned and borrowed operands in one value");
        own = k->v[i]->own;
    }
    return own;
}

static bool takes_apart(IrOp op) {
    return op == IR_DESTRUCTURE_STRUCT_OP || op == IR_DESTRUCTURE_TUPLE_OP || op == IR_UNCHECKED_ENUM_DATA_OP;
}

static IrOwn own_of_x(const Make *k) {
    if (k->op == IR_UNCHECKED_OWNERSHIP_OP) return k->v[0]->own == IR_NONE ? IR_NONE : (IrOwn)k->at->number;
    if (k->op == IR_LOAD_OP) return k->at->flags & IR_F_TRIVIAL ? IR_NONE : IR_OWNED;
    if (k->op == IR_PARTIAL_APPLY_OP) return k->at->flags & IR_F_ON_STACK ? IR_NONE : IR_OWNED;
    return IR_NONE;                                         /* undef */
}

static IrOwn own_of(Make *k, char letter, const Ty *ty) {
    IrOwn first = k->n ? k->v[0]->own : IR_NONE;
    switch (letter) {
    case 'o':
        if (k->op == IR_COPY_VALUE_OP || k->op == IR_MOVE_VALUE_OP) return first == IR_NONE ? IR_NONE : IR_OWNED;
        if (k->op == IR_BUILTIN_OP || k->op == IR_UNCONDITIONAL_CAST_REF_OP) {
            return is_trivial(k, ty) ? IR_NONE : IR_OWNED;
        }
        return IR_OWNED;
    case 'g':
        if (k->op == IR_BEGIN_BORROW_OP) return first == IR_NONE ? IR_NONE : IR_GUARANTEED;
        return is_trivial(k, ty) ? IR_NONE : IR_GUARANTEED;
    case 'p':
        return first == IR_NONE || is_trivial(k, ty) ? IR_NONE : IR_GUARANTEED;
    case 'f': {
        IrOwn own = forwarded(k);
        return own != IR_NONE && takes_apart(k->op) && is_trivial(k, ty) ? IR_NONE : own;
    }
    case 'u': return IR_UNOWNED;
    case 'x': return own_of_x(k);
    default: return IR_NONE;
    }
}

/* ---- Results ---- */

/* Gives back its operand, be it an object or an address. */
static bool is_mark(IrOp op) {
    return op == IR_MARK_UNINIT_OP || op == IR_CHECK_NONCOPYABLE_OP || op == IR_DROP_DEINIT_OP;
}

typedef struct Shape {
    const Ty *ty;
    bool is_addr;
    IrOwn own;
} Shape;
typedef struct Shapes {
    Shape one;                       /* used for the common case of a single result */
    Shape *items;
    uint32_t count;
} Shapes;

static void room_for_shapes(Make *k, Shapes *s, uint32_t count) {
    s->count = count;
    s->items = count <= 1 ? &s->one : ONE_NEW_N(k->cx->arena, Shape, count);
    s->one = (Shape){NULL, false, IR_NONE};
}

static IrOwn conv_own(Make *k, IrConv c, const Ty *ty) {
    IrOwn own = own_of_conv(c);
    return own != IR_NONE && ty_known(ty) && is_trivial(k, ty) ? IR_NONE : own;
}

/* The direct results of a call; for begin_apply what it yields, and the token. */
static void call_shapes(Make *k, Shapes *s) {
    const IrSig *sig = k->callee;
    if (k->op == IR_BEGIN_APPLY_OP) {
        room_for_shapes(k, s, sig->yield_count + 1);
        for (uint32_t i = 0; i < sig->yield_count; i++) {
            IrConv c = sig->yields[i].conv;
            bool is_addr = ir_conv_is_addr(c);
            s->items[i] = (Shape){sig->yields[i].ty, is_addr, is_addr ? IR_NONE : conv_own(k, c, sig->yields[i].ty)};
        }
        s->items[sig->yield_count] = (Shape){ty_builtin(k->cx, "SILToken"), false, IR_NONE};
        return;
    }
    room_for_shapes(k, s, sig->result_count - ir_sig_indirect_results(sig));
    for (uint32_t i = 0, to = 0; i < sig->result_count; i++) {
        IrConv c = sig->results[i].conv;
        if (!ir_conv_is_addr(c)) {
            bool is_addr = ir_conv_is_direct_addr(c);
            s->items[to++] = (Shape){sig->results[i].ty, is_addr, is_addr ? IR_NONE : conv_own(k, c, sig->results[i].ty)};
        }
    }
}

static bool destructure_shapes(Make *k, Shapes *s) {
    const Ty *ty = k->v[0]->ty;
    const Ty *const *parts = NULL;
    uint32_t count = 0;
    if (k->op == IR_DESTRUCTURE_TUPLE_OP) {
        if (!ty_is(ty, TY_TUPLE)) return bug(k, "the operand is not a tuple");
        count = ty->as.tuple.count;
    } else if (!tl_parts(k->cx, ty, generics_of(k), &parts, &count)) {
        return refuse(k, ONE_WHY_UNKNOWN, "the fields of a struct are not known");
    }
    room_for_shapes(k, s, count);
    for (uint32_t i = 0; i < count; i++) {
        const Ty *part = parts ? parts[i] : ty->as.tuple.elems[i].type;
        s->items[i] = (Shape){part, false, own_of(k, 'f', part)};
    }
    return true;
}

static bool given_shapes(Make *k, Shapes *s) {
    const char *letters = k->results;
    if (strlen(letters) != k->given_count) return bug(k, "wrong number of result types");
    room_for_shapes(k, s, k->given_count);
    for (uint32_t i = 0; i < k->given_count; i++) {
        s->items[i] = (Shape){k->given[i], letters[i] == 'a', own_of(k, letters[i], k->given[i])};
    }
    return true;
}

static bool takes_result_types(IrOp op) { return op == IR_BUILTIN_OP || op == IR_OBJC_PROTOCOL_OP; }

static bool find_shapes(Make *k, Shapes *s) {
    k->results = ir_op_info[k->op].results;
    if (k->op == IR_BUILTIN_OP) k->results = ir_builtins[ir_find_builtin(k->at->text)].results;
    if (k->given_count && !takes_result_types(k->op)) return bug(k, "the types of its results are not given but found");

    if (takes_result_types(k->op)) {
        if (!given_shapes(k, s)) return false;
    } else if (k->op == IR_DESTRUCTURE_STRUCT_OP || k->op == IR_DESTRUCTURE_TUPLE_OP) {
        if (!destructure_shapes(k, s)) return false;
    } else if (k->results[0] == 'c') {
        call_shapes(k, s);
    } else if (k->results[0]) {
        room_for_shapes(k, s, 1);
        s->one.ty = result_type(k);
        if (ty_known(s->one.ty)) s->one.own = own_of(k, k->results[0], s->one.ty);
        s->one.is_addr = k->results[0] == 'a' || (is_mark(k->op) && k->v[0]->is_addr);
    } else {
        room_for_shapes(k, s, 0);
    }
    for (uint32_t i = 0; k->ok && i < s->count; i++) {
        if (!ty_known(s->items[i].ty)) return refuse(k, ONE_WHY_UNKNOWN, "the type of a result is not known");
    }
    return k->ok;
}

/* ---- Putting it together ---- */

static void *copied(Arena *arena, const void *items, uint32_t count, size_t size) {
    if (!count) return NULL;
    void *copy = one_alloc(arena, count * size);
    memcpy(copy, items, count * size);
    return copy;
}

static void copy_attributes(Arena *arena, IrAttrs *at) {
    at->confs = copied(arena, at->confs, at->conf_count, sizeof *at->confs);
    at->cases = copied(arena, at->cases, at->case_count, sizeof *at->cases);
    at->succs = copied(arena, at->succs, at->succ_count, sizeof *at->succs);
    at->text = at->text.len ? sv_make(copied(arena, at->text.ptr, at->text.len, 1), at->text.len) : sv_empty();
}

static void place(IrInst *i, IrBlock *block, IrInst *before) {
    i->block = block;
    i->next = before;
    i->prev = before ? before->prev : block->last;
    if (i->prev) i->prev->next = i; else block->first = i;
    if (before) before->prev = i; else block->last = i;
}

/* The instruction, its values and its lists are one piece of memory: there are very many of them. Code that cannot be
 * reached gets one that is in no block and counts as no use. */
static IrInst *build(const Make *k, const Shapes *s, IrInst *before) {
    IrFunc *f = k->b->f;
    Arena *arena = k->cx->arena;
    size_t size = sizeof(IrInst) + s->count * (sizeof(IrValue) + sizeof(IrValue *)) + k->n * sizeof(IrValue *);
    IrInst *i = one_alloc(arena, size);
    IrValue *values = (IrValue *)(void *)(i + 1);
    IrValue **results = (IrValue **)(void *)(values + s->count);
    i->op = k->op;
    i->loc = k->b->loc;
    i->scope = k->b->scope;
    i->at = *k->at;
    copy_attributes(arena, &i->at);
    if (k->b->implicit) i->at.flags |= IR_F_IMPLICIT;

    IrBlock *block = before ? before->block : k->b->block;
    i->operands = results + s->count;
    i->operand_count = k->n;
    for (uint32_t n = 0; n < k->n; n++) {
        i->operands[n] = k->v[n];
        if (block) k->v[n]->uses++;
    }
    i->results = results;
    i->result_count = s->count;
    bool is_variable = k->op == IR_ALLOC_STACK_OP || k->op == IR_ALLOC_BOX_OP;
    for (uint32_t n = 0; n < s->count; n++) {
        values[n] = (IrValue){.ty = s->items[n].ty, .is_addr = s->items[n].is_addr, .own = s->items[n].own, .def = i,
                              .block = block, .index = n, .id = f->value_count++,
                              .var = is_variable ? k->at->decl : NULL};
        results[n] = &values[n];
    }
    if (k->op == IR_DEBUG_VALUE_OP && !k->v[0]->var) k->v[0]->var = k->at->decl;
    if (block) place(i, block, before);
    return i;
}

/* Stands for an instruction that was refused. Its one result has no known type, so nobody can take it for real. */
static IrInst *build_undef(Make *k, IrInst *before) {
    const Ty *unknown = ty_unknown(k->cx);
    k->b->f->refused = true;
    const IrAttrs at = {.ty = unknown};
    const Make undef = {.b = k->b, .cx = k->cx, .op = IR_UNDEF_OP, .at = &at};
    Shapes s = {.one = {unknown, false, IR_NONE}, .count = 1};
    s.items = &s.one;
    return build(&undef, &s, before);
}

static bool check_place(Make *k, const IrInst *before) {
    bool is_term = (ir_op_info[k->op].flags & IR_OPF_TERM) != 0;
    if (before) return !is_term || bug(k, "a block can end only at its end");
    const IrBlock *block = k->b->block;
    bool ended = block && block->last && (ir_op_info[block->last->op].flags & IR_OPF_TERM);
    return !ended || bug(k, "the block has ended already");
}

IrInst *ir_make(IrB *b, IrInst *before, IrOp op, IrValue *const *operands, uint32_t operand_count, const IrAttrs *at,
                const Ty *const *result_types, uint32_t result_count) {
    static const IrAttrs none;
    Make k = {.b = b, .cx = b->m->cx, .op = op, .v = operands, .n = operand_count, .at = at ? at : &none,
              .given = result_types, .given_count = result_count, .ok = true};
    Shapes s;
    if (check_place(&k, before) && check_attributes(&k) && check_operands(&k) && check_members(&k) &&
        find_shapes(&k, &s)) {
        IrInst *i = build(&k, &s, before);
        if (!before && (ir_op_info[op].flags & IR_OPF_TERM)) b->block = NULL;
        return i;
    }
    return build_undef(&k, before);
}

/* A generated call can reuse a C declaration whose parameters still have the imported Swift
 * wrappers. Only accept a single, layout-identical scalar, including a nullable C pointer. */
static bool wraps_scalar(OneCx *cx, const Ty *type, const Ty *scalar) {
    if (!ty_is(scalar, TY_BUILTIN) || !ty_is(type, TY_NOMINAL)) return false;
    const Ty *payload = ty_wrapped(cx, type);
    if (payload && scalar != ty_builtin(cx, "RawPointer")) return false;
    const Ty *const *fields;
    uint32_t count;
    if (!tl_parts(cx, payload ? payload : type, NULL, &fields, &count) || count != 1) return false;
    if (fields[0] != scalar && !(scalar == ty_builtin(cx, "Word") && fields[0] == ty_builtin(cx, "Int64"))) return false;
    const TlInfo *src = tl_info(cx, scalar, NULL), *dst = tl_info(cx, type, NULL);
    return src->is.known && src->fixed && dst->is.known && dst->is.trivial && dst->fixed &&
           src->size == dst->size && src->align == dst->align;
}

static IrValue *const *c_arguments(IrB *b, IrValue *const *args, uint32_t count) {
    if (count < 2 || !args[0] || !args[0]->def || args[0]->def->op != IR_FUNCTION_REF_OP) return args;
    const IrFunc *callee = args[0]->def->at.func;
    if (!callee || !callee->is_declaration) return args;
    const IrSig *sig = callee->sig;
    if (!sig || sig->rep != IR_REP_C || sig->generics || sig->param_count != count - 1 ||
        (sig->foreign && sig->foreign->variadic)) return args;
    bool adapt = false;
    for (uint32_t i = 1; i < count; ++i) {
        const IrSlotTy *param = &sig->params[i - 1];
        if (!args[i] || param->conv != IR_IN_TRIVIAL || args[i]->is_addr || args[i]->own != IR_NONE) return args;
        if (args[i]->ty == param->ty) continue;
        if (sig->foreign && sig->foreign->params) {
            AbiForeignKind kind = sig->foreign->params[i - 1].kind;
            if (kind == ABI_F_RECORD || kind == ABI_F_HOMOGENEOUS) return args;
        }
        if (!wraps_scalar(b->m->cx, param->ty, args[i]->ty)) return args;
        adapt = true;
    }
    if (!adapt) return args;
    IrValue **converted = ONE_NEW_N(b->m->cx->scratch, IrValue *, count);
    converted[0] = args[0];
    for (uint32_t i = 1; i < count; ++i) {
        const Ty *want = sig->params[i - 1].ty;
        converted[i] = args[i]->ty == want ? args[i] : irb_cast(b, IR_UNCHECKED_BITCAST_OP, args[i], want);
    }
    return converted;
}

IrInst *irb_inst(IrB *b, IrOp op, IrValue *const *operands, uint32_t operand_count, const IrAttrs *at,
                 const Ty *const *result_types, uint32_t result_count) {
    if (op == IR_APPLY_OP && operands && b->block && (!at || (!at->sig && !at->subs)))
        operands = c_arguments(b, operands, operand_count);
    return ir_make(b, NULL, op, operands, operand_count, at, result_types, result_count);
}

/* ---- Blocks ---- */

static IrBlock *new_block(IrFunc *f) {
    Arena *arena = f->module->cx->arena;
    IrBlock *block = ONE_NEW(arena, IrBlock);
    block->id = f->block_count++;
    block->func = f;
    *ONE_PUSH(arena, &f->blocks) = block;
    return block;
}

static IrValue *new_param(IrBlock *block, const Ty *ty, bool is_addr, IrOwn own) {
    IrFunc *f = block->func;
    Arena *arena = f->module->cx->arena;
    IrValue *v = ONE_NEW(arena, IrValue);
    *v = (IrValue){.ty = ty, .is_addr = is_addr, .own = own, .block = block, .index = block->params.count,
                   .id = f->value_count++};
    *ONE_PUSH(arena, &block->params) = v;
    return v;
}

IrB ir_builder(IrFunc *f) {
    IrB b = {.m = f->module, .f = f, .loc = f->loc};
    if (f->blocks.count) {
        one_refuse(f->module->cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_BASE, f->loc, "a function gets a second body");
        f->refused = true;
        return b;
    }
    /* A late request can fill an existing declaration, including a nested
     * closure with no request of its own. Revisit its slot before emission. */
    if (f->id < b.m->next_func) b.m->next_func = f->id;
    f->is_declaration = false;
    b.block = new_block(f);
    const IrSig *sig = f->sig;
    for (uint32_t i = 0; i < sig->result_count; i++) {
        if (ir_conv_is_addr(sig->results[i].conv)) new_param(b.block, sig->results[i].ty, true, IR_NONE);
    }
    if (ir_sig_error_addr(sig)) new_param(b.block, sig->error->ty, true, IR_NONE);
    for (uint32_t i = 0; i < sig->param_count; i++) {
        IrConv c = sig->params[i].conv;
        new_param(b.block, sig->params[i].ty, ir_conv_is_addr(c), own_of_conv(c));
    }
    return b;
}

IrBlock *irb_block(IrB *b) { return new_block(b->f); }

IrValue *irb_param(IrB *b, IrBlock *block, const Ty *ty, bool is_addr, IrOwn own) {
    (void)b;
    return new_param(block, ty, is_addr, is_addr ? IR_NONE : own);
}

void irb_at(IrB *b, IrBlock *block) { b->block = block; }

uint32_t irb_new_opened(IrB *b) { return b->f->opened_count++; }

/* ---- Shortcuts ---- */

static IrValue *first_result(IrInst *i) { return i->result_count ? i->results[0] : NULL; }

static IrValue *make1(IrB *b, IrOp op, IrValue *v, const IrAttrs *at) {
    return first_result(irb_inst(b, op, &v, 1, at, NULL, 0));
}
static IrValue *make2(IrB *b, IrOp op, IrValue *v, IrValue *w, const IrAttrs *at) {
    IrValue *const both[2] = {v, w};
    return first_result(irb_inst(b, op, both, 2, at, NULL, 0));
}
static IrValue *make0(IrB *b, IrOp op, const IrAttrs *at) {
    return first_result(irb_inst(b, op, NULL, 0, at, NULL, 0));
}

/* False if it is not known; the function is refused then. */
static bool type_is_trivial(IrB *b, const Ty *ty, bool *trivial) {
    TlClass c = tl_class(b->m->cx, ty, b->f->generics);
    *trivial = c.known && c.trivial;
    if (c.known) return true;
    b->f->refused = true;
    return one_refuse(b->m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, b->loc,
                      "it is not known whether a type is trivial");
}

IrValue *irb_alloc_stack(IrB *b, const Ty *ty, const Dcl *var) {
    return make0(b, IR_ALLOC_STACK_OP, &(IrAttrs){.ty = ty, .decl = var});
}
void irb_dealloc_stack(IrB *b, IrValue *addr) { make1(b, IR_DEALLOC_STACK_OP, addr, NULL); }

IrValue *irb_alloc_box(IrB *b, const Ty *ty, const Dcl *var) {
    const Ty *box = ty_builtin(b->m->cx, "NativeObject");
    return make0(b, IR_ALLOC_BOX_OP, &(IrAttrs){.ty = ty, .ty2 = box, .decl = var});
}
IrValue *irb_project_box(IrB *b, IrValue *box, const Ty *ty) {
    return make1(b, IR_PROJECT_BOX_OP, box, &(IrAttrs){.ty = ty});
}

IrValue *irb_load(IrB *b, IrValue *addr, uint32_t how) {
    bool trivial;
    if (type_is_trivial(b, addr->ty, &trivial) && trivial) how = IR_F_TRIVIAL;
    return make1(b, IR_LOAD_OP, addr, &(IrAttrs){.flags = how});
}
/* Of a trivial type this is an ordinary load, and irb_end_borrow of the result does nothing. */
IrValue *irb_load_borrow(IrB *b, IrValue *addr) {
    bool trivial;
    if (type_is_trivial(b, addr->ty, &trivial) && trivial) {
        return make1(b, IR_LOAD_OP, addr, &(IrAttrs){.flags = IR_F_TRIVIAL});
    }
    return make1(b, IR_LOAD_BORROW_OP, addr, NULL);
}
void irb_store(IrB *b, IrValue *value, IrValue *addr, uint32_t how) {
    /* By the type and not by the value: `.none` owns nothing, but what it replaces may. */
    bool trivial;
    if (type_is_trivial(b, addr->ty, &trivial) && trivial) how = IR_F_TRIVIAL;
    make2(b, IR_STORE_OP, value, addr, &(IrAttrs){.flags = how});
}
void irb_assign(IrB *b, IrValue *value, IrValue *addr) { make2(b, IR_ASSIGN_OP, value, addr, NULL); }
IrValue *irb_mark_uninit(IrB *b, IrValue *v, IrUninit kind, const Dcl *decl) {
    return make1(b, IR_MARK_UNINIT_OP, v, &(IrAttrs){.number = kind, .decl = decl});
}
void irb_copy_addr(IrB *b, IrValue *from, IrValue *to, uint32_t how) {
    make2(b, IR_COPY_ADDR_OP, from, to, &(IrAttrs){.flags = how});
}
void irb_destroy_addr(IrB *b, IrValue *addr) { make1(b, IR_DESTROY_ADDR_OP, addr, NULL); }
IrValue *irb_begin_access(IrB *b, IrValue *addr, IrAccess kind, bool dynamic) {
    return make1(b, IR_BEGIN_ACCESS_OP, addr, &(IrAttrs){.number = kind, .flags = dynamic ? IR_F_DYNAMIC : 0});
}
void irb_end_access(IrB *b, IrValue *access) { make1(b, IR_END_ACCESS_OP, access, NULL); }

/* A value without ownership owes nothing, whatever its type. */
IrValue *irb_copy(IrB *b, IrValue *v) {
    return v->own == IR_NONE && !v->is_addr ? v : make1(b, IR_COPY_VALUE_OP, v, NULL);
}
void irb_destroy(IrB *b, IrValue *v) {
    if (v->own != IR_NONE || v->is_addr) make1(b, IR_DESTROY_VALUE_OP, v, NULL);
}
IrValue *irb_borrow(IrB *b, IrValue *v) {
    return v->own == IR_NONE && !v->is_addr ? v : make1(b, IR_BEGIN_BORROW_OP, v, NULL);
}
void irb_end_borrow(IrB *b, IrValue *v) {
    if (v->own != IR_NONE || v->is_addr) make1(b, IR_END_BORROW_OP, v, NULL);
}

IrValue *irb_int(IrB *b, const Ty *builtin, int64_t value) {
    char digits[24];
    int len = snprintf(digits, sizeof digits, "%lld", (long long)value);
    return make0(b, IR_INTEGER_LITERAL_OP, &(IrAttrs){.ty = builtin, .text = sv_make(digits, (uint32_t)len)});
}
IrValue *irb_float(IrB *b, const Ty *builtin, uint64_t bits) {
    return make0(b, IR_FLOAT_LITERAL_OP, &(IrAttrs){.ty = builtin, .number = bits});
}
IrValue *irb_string(IrB *b, StrView bytes, IrStrKind kind) {
    return make0(b, IR_STRING_LITERAL_OP, &(IrAttrs){.text = bytes, .number = kind});
}
IrValue *irb_func_ref(IrB *b, IrFunc *f) { return make0(b, IR_FUNCTION_REF_OP, &(IrAttrs){.func = f}); }
IrValue *irb_global_addr(IrB *b, IrGlobal *g, bool may_need_init) {
    bool through_addressor = may_need_init && g && g->addressor;
    return make0(b, through_addressor ? IR_GLOBAL_INIT_ADDR_OP : IR_GLOBAL_ADDR_OP, &(IrAttrs){.global = g});
}
IrValue *irb_metatype(IrB *b, const Ty *metatype) {
    const Ty *formal = metatype->meta == TY_META_NONE ? metatype : ty_metatype_as(b->m->cx, metatype, TY_META_NONE);
    return make0(b, IR_METATYPE_OP, &(IrAttrs){.ty = formal, .number = metatype->meta});
}
IrValue *irb_index_addr(IrB *b, IrValue *base, IrValue *n) { return make2(b, IR_INDEX_ADDR_OP, base, n, NULL); }

IrValue *irb_struct(IrB *b, const Ty *ty, IrValue *const *fields, uint32_t count) {
    return first_result(irb_inst(b, IR_STRUCT_OP, fields, count, &(IrAttrs){.ty = ty}, NULL, 0));
}
IrValue *irb_field(IrB *b, IrValue *base, const Dcl *field) {
    IrOp op = base->is_addr ? IR_STRUCT_ELEMENT_ADDR_OP
            : ty_is_class(b->m->cx, base->ty, b->f->generics) ? IR_REF_ELEMENT_ADDR_OP : IR_STRUCT_EXTRACT_OP;
    return make1(b, op, base, &(IrAttrs){.decl = field});
}
IrValue *irb_tuple(IrB *b, const Ty *ty, IrValue *const *elems, uint32_t count) {
    return first_result(irb_inst(b, IR_TUPLE_OP, elems, count, &(IrAttrs){.ty = ty}, NULL, 0));
}
IrValue *irb_elem(IrB *b, IrValue *base, uint32_t index) {
    return make1(b, base->is_addr ? IR_TUPLE_ELEMENT_ADDR_OP : IR_TUPLE_EXTRACT_OP, base, &(IrAttrs){.index = index});
}
IrValue *const *irb_destructure(IrB *b, IrValue *v, uint32_t *count) {
    IrOp op = ty_is(v->ty, TY_TUPLE) ? IR_DESTRUCTURE_TUPLE_OP : IR_DESTRUCTURE_STRUCT_OP;
    const IrInst *i = irb_inst(b, op, &v, 1, NULL, NULL, 0);
    *count = i->result_count;
    return i->results;
}
IrValue *irb_enum(IrB *b, const Ty *ty, const Dcl *the_case, IrValue *payload) {
    const IrAttrs at = {.ty = ty, .decl = the_case};
    return first_result(irb_inst(b, IR_ENUM_OP, &payload, payload ? 1 : 0, &at, NULL, 0));
}

/* ---- Calls ---- */

/* `first`, `second` if it is not NULL, and the others, in one list that lives until the function is done. */
static IrValue *const *join(IrB *b, IrValue *first, IrValue *second, IrValue *const *others, uint32_t count,
                            uint32_t *total) {
    IrValue **all = ONE_NEW_N(b->m->cx->scratch, IrValue *, (size_t)count + 2);
    uint32_t n = 0;
    all[n++] = first;
    if (second) all[n++] = second;
    for (uint32_t i = 0; i < count; i++) all[n++] = others[i];
    *total = n;
    return all;
}

IrValue *irb_apply(IrB *b, IrValue *callee, const Substs *subs, IrValue *const *args, uint32_t arg_count,
                   uint32_t flags) {
    uint32_t n;
    IrValue *const *all = join(b, callee, NULL, args, arg_count, &n);
    return first_result(irb_inst(b, IR_APPLY_OP, all, n, &(IrAttrs){.subs = subs, .flags = flags}, NULL, 0));
}

void irb_try_apply(IrB *b, IrValue *callee, const Substs *subs, IrValue *const *args, uint32_t arg_count,
                   uint32_t flags, IrBlock *normal, IrBlock *error) {
    uint32_t n;
    IrValue *const *all = join(b, callee, NULL, args, arg_count, &n);
    IrSucc succs[2] = {{normal, n, 0}, {error, n, 0}};
    const IrAttrs at = {.subs = subs, .flags = flags, .succs = succs, .succ_count = 2};
    irb_inst(b, IR_TRY_APPLY_OP, all, n, &at, NULL, 0);
}

IrValue *irb_partial_apply(IrB *b, IrValue *callee, const Substs *subs, IrValue *isolation, IrValue *const *captures,
                           uint32_t count, const IrSig *result, bool on_stack) {
    uint32_t n;
    IrValue *const *all = join(b, callee, isolation, captures, count, &n);
    uint32_t flags = (on_stack ? IR_F_ON_STACK : 0u) | (isolation ? IR_F_ISOLATED_ANY : 0u);
    const IrAttrs at = {.subs = subs, .sig = result, .flags = flags};
    return first_result(irb_inst(b, IR_PARTIAL_APPLY_OP, all, n, &at, NULL, 0));
}

IrValue *irb_builtin(IrB *b, const char *name, const Substs *subs, const Ty *result, IrValue *const *args,
                     uint32_t arg_count) {
    const IrAttrs at = {.text = sv_from_cstr(name), .subs = subs};
    bool has_result = result && !ty_is_void(result);
    return first_result(irb_inst(b, IR_BUILTIN_OP, args, arg_count, &at, &result, has_result ? 1 : 0));
}

IrValue *irb_cast(IrB *b, IrOp op, IrValue *v, const Ty *to) { return make1(b, op, v, &(IrAttrs){.ty = to}); }

/* ---- Ends of blocks ---- */

void irb_cond_fail(IrB *b, IrValue *flag, const char *message) {
    make1(b, IR_COND_FAIL_OP, flag, &(IrAttrs){.text = sv_from_cstr(message)});
}
void irb_br(IrB *b, IrBlock *to, IrValue *const *args, uint32_t count) {
    IrSucc succ = {to, 0, count};
    irb_inst(b, IR_BR_OP, args, count, &(IrAttrs){.succs = &succ, .succ_count = 1}, NULL, 0);
}
void irb_cond_br(IrB *b, IrValue *cond, IrBlock *yes, IrBlock *no) {
    IrSucc succs[2] = {{yes, 1, 0}, {no, 1, 0}};
    make1(b, IR_COND_BR_OP, cond, &(IrAttrs){.succs = succs, .succ_count = 2});
}
void irb_switch_enum(IrB *b, IrValue *v, const IrCase *cases, IrBlock *const *blocks, uint32_t count) {
    IrSucc *succs = ONE_NEW_N(b->m->cx->scratch, IrSucc, count ? count : 1);
    for (uint32_t i = 0; i < count; i++) succs[i] = (IrSucc){blocks[i], 1, 0};
    IrOp op = v->is_addr ? IR_SWITCH_ENUM_ADDR_OP : ty_is(v->ty, TY_BUILTIN) ? IR_SWITCH_VALUE_OP : IR_SWITCH_ENUM_OP;
    make1(b, op, v, &(IrAttrs){.cases = cases, .case_count = count, .succs = succs, .succ_count = count});
}
void irb_return(IrB *b, IrValue *v) { irb_return_all(b, &v, v ? 1 : 0); }
void irb_return_all(IrB *b, IrValue *const *values, uint32_t count) {
    irb_inst(b, IR_RETURN_OP, values, count, NULL, NULL, 0);
}
void irb_throw(IrB *b, IrValue *error) { irb_inst(b, IR_THROW_OP, &error, error ? 1 : 0, NULL, NULL, 0); }
void irb_unreachable(IrB *b) { irb_inst(b, IR_UNREACHABLE_OP, NULL, 0, NULL, NULL, 0); }

/* ---- What the text leaves out ---- */

/* One conformance of `type` for each protocol of the existential. Nothing if one of them is not known. */
static void fill_conformances(OneCx *cx, const Ty *type, const Ty *exist, const GenSig *in, IrAttrs *at) {
    if (at->conf_count || !type || !ty_is(exist, TY_EXIST) || !exist->as.exist.proto_count) return;
    uint32_t count = exist->as.exist.proto_count;
    const Conf **confs = ONE_NEW_N(cx->scratch, const Conf *, count);
    for (uint32_t i = 0; i < count; i++) {
        if (ty_conforms(cx, type, exist->as.exist.protos[i], in, &confs[i]) != TY_YES) return;
    }
    at->confs = confs;
    at->conf_count = count;
}

static void fill_witness(OneCx *cx, const GenSig *in, IrAttrs *at) {
    const Dcl *proto = at->decl ? dcl_nominal(cx, at->decl) : NULL;
    if (at->conf_count || !at->ty || !proto || proto->kind != DCL_PROTOCOL) return;
    const Conf **conf = ONE_NEW(cx->scratch, const Conf *);
    if (ty_conforms(cx, at->ty, proto, in, conf) != TY_YES) return;
    at->confs = conf;
    at->conf_count = 1;
}

/* A closure has the signature of its function without the captures. */
static void fill_closure(OneCx *cx, IrValue *const *v, uint32_t count, const GenSig *in, IrAttrs *at) {
    uint32_t first = at->flags & IR_F_ISOLATED_ANY ? 2 : 1;
    if (at->sig || count < first || !ty_is(v[0]->ty, TY_LFUNC)) return;
    uint32_t mark = one_mark(cx);
    const IrSig *sig = ir_sig_subst(cx, v[0]->ty->as.lfunc, at->subs, in);
    if (sig && count - first <= sig->param_count) sig = tl_sig_applied(cx, sig, count - first);
    else sig = NULL;
    cx->refusals.count = mark;                              /* the caller sees that the signature is missing */
    if (!sig) return;
    IrSig made = *sig;
    if (at->flags & IR_F_ISOLATED_ANY) made.erased_iso = true;
    if (at->flags & IR_F_ON_STACK) made.noescape = true;
    at->sig = ir_sig(cx, &made);
}

static const Ty *plain_tuple(OneCx *cx, IrValue *const *v, uint32_t count) {
    TyElem *elems = ONE_NEW_N(cx->scratch, TyElem, count ? count : 1);
    for (uint32_t i = 0; i < count; i++) elems[i].type = v[i]->ty;
    return ty_tuple(cx, elems, count);
}

void ir_fill(OneCx *cx, IrOp op, IrValue *const *v, uint32_t count, const GenSig *in, IrAttrs *at) {
    const Ty *first = count ? v[0]->ty : NULL;
    switch (op) {
    case IR_ALLOC_BOX_OP:
        if (!at->ty2) at->ty2 = ty_builtin(cx, "NativeObject");
        break;
    case IR_TUPLE_OP:
        if (!at->ty) at->ty = plain_tuple(cx, v, count);
        break;
    case IR_SELECT_ENUM_OP: case IR_SELECT_ENUM_ADDR_OP:
        if (!at->ty && count > 1) at->ty = v[1]->ty;
        break;
    case IR_PROJECT_BLOCK_STORAGE_OP:
        if (!at->ty && ty_is(first, TY_BLOCK_STORAGE)) at->ty = first->as.inner;
        break;
    case IR_INIT_EXISTENTIAL_ADDR_OP:
        if (!at->ty2 && at->ty) at->ty2 = tl_lower(cx, at->ty, tl_opaque());
        fill_conformances(cx, at->ty, first, in, at);
        break;
    case IR_INIT_EXISTENTIAL_REF_OP:
        fill_conformances(cx, first, at->ty, in, at);
        break;
    case IR_INIT_EXISTENTIAL_META_OP:
        if (ty_is(first, TY_METATYPE) && ty_is(at->ty, TY_EXIST_META)) {
            fill_conformances(cx, first->as.inner, at->ty->as.inner, in, at);
        }
        break;
    case IR_ALLOC_ERROR_BOX_OP:
        fill_conformances(cx, at->ty2, at->ty, in, at);
        break;
    case IR_WITNESS_METHOD_OP:
        fill_witness(cx, in, at);
        break;
    case IR_PARTIAL_APPLY_OP:
        fill_closure(cx, v, count, in, at);
        break;
    default:
        break;
    }
}
