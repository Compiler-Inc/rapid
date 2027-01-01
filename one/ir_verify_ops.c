/*
 * ir_verify_ops.c: one instruction at a time: the rows of ir_ops.def, attributes, types, ownership of what it makes,
 * and what a terminator hands to its successors. Nothing here depends on the path that led to the instruction.
 */
#include "ir_pass.h"

#include <stdlib.h>

/* ---- Small questions about types ---- */

static bool is_builtin(const Ty *t, const char *name) { return ty_is(t, TY_BUILTIN) && sv_eq_cstr(t->as.builtin, name); }
static bool is_bool(const Ty *t) { return is_builtin(t, "Int1"); }
static bool is_lfunc(const Ty *t, const IrSig *sig) { return ty_is(t, TY_LFUNC) && t->as.lfunc == sig; }

static bool fits_function(Vf *v, const TyFunc *formal, const IrSig *sig) {
    (void)v;
    return formal->async == sig->async && (formal->thrown == NULL || sig->error != NULL);
}

bool vf_fits(Vf *v, const Ty *formal, const Ty *actual) {
    if (formal == actual) return true;
    if (!formal || !actual) return false;
    if (formal->kind == TY_FUNC && actual->kind == TY_LFUNC) return fits_function(v, &formal->as.func, actual->as.lfunc);
    if (formal->kind != actual->kind) return false;
    if (formal->kind == TY_METATYPE || formal->kind == TY_EXIST_META)
        return formal->as.inner == actual->as.inner && formal->meta == TY_META_NONE;
    if (formal->kind == TY_TUPLE) {
        if (formal->as.tuple.count != actual->as.tuple.count) return false;
        for (uint32_t i = 0; i < formal->as.tuple.count; i++)
            if (!vf_fits(v, formal->as.tuple.elems[i].type, actual->as.tuple.elems[i].type)) return false;
        return true;
    }
    const Ty *f = ty_wrapped(v->cx, formal), *a = ty_wrapped(v->cx, actual);
    return f && a && vf_fits(v, f, a);
}

/* ---- Attributes ---- */

static bool has_letter(const char *letters, char c) {
    for (; *letters; letters++) if (*letters == c) return true;
    return false;
}

/* `wanted`: the table names it. `may_lack`: it can still be missing. */
static bool attribute(Vf *v, bool wanted, bool may_lack, bool there, const char *what) {
    if (wanted && !there && !may_lack) return VF_BAD(v, "attribute %s is missing", what);
    if (!wanted && there) return VF_BAD(v, "attribute %s does not belong here", what);
    return true;
}

static bool attributes(Vf *v, const IrInst *i) {
    const char *a = ir_op_info[i->op].attributes;
    const IrAttrs *at = &i->at;
    bool only_debug = i->op == IR_ALLOC_STACK_OP || i->op == IR_ALLOC_BOX_OP || i->op == IR_MARK_UNINIT_OP ||
                      i->op == IR_DEBUG_VALUE_OP;
    bool no_tail = (i->op == IR_ALLOC_REF_OP && !i->operand_count) || (i->op == IR_ALLOC_REF_DYNAMIC_OP && i->operand_count == 1);
    if (no_tail && at->ty2) return VF_BAD(v, "a tail without a length");
    return attribute(v, has_letter(a, 'T'), false, at->ty != NULL, "type") &&
           attribute(v, has_letter(a, 'U'), no_tail, at->ty2 != NULL, "second type") &&
           attribute(v, has_letter(a, 'D'), only_debug, at->decl != NULL, "declaration") &&
           attribute(v, has_letter(a, 'S'), true, at->subs != NULL, "substitutions") &&
           attribute(v, has_letter(a, 'C'), true, at->conf_count != 0, "conformances") &&
           attribute(v, has_letter(a, 'F'), false, at->func != NULL, "function") &&
           attribute(v, has_letter(a, 'H'), true, at->func2 != NULL, "second function") &&
           attribute(v, has_letter(a, 'G'), false, at->global != NULL, "global") &&
           attribute(v, has_letter(a, 'P'), i->op == IR_APPLY_OP, at->sig != NULL, "signature") &&
           attribute(v, has_letter(a, 'B'), false, at->succ_count != 0, "successors") &&
           attribute(v, has_letter(a, 'K'), false, at->case_count != 0, "cases") &&
           attribute(v, has_letter(a, 'X'), true, at->text.len != 0, "text") &&
           attribute(v, has_letter(a, 'N'), true, at->number != 0, "number") &&
           attribute(v, has_letter(a, 'I'), true, at->index != 0, "index") &&
           attribute(v, has_letter(a, 'L'), true, (at->flags & ~(uint32_t)IR_F_IMPLICIT) != 0, "flags");
}

/* ---- Operands by letter ---- */

static bool made_by(const IrValue *x, IrOp op) { return x->def && x->def->op == op; }

/* Instructions for which an unowned value is as good as another. */
static bool takes_unowned(IrOp op) { return op == IR_COPY_VALUE_OP || op == IR_COPY_UNOWNED_OP || op == IR_UNCHECKED_OWNERSHIP_OP; }

static bool operand(Vf *v, const IrInst *i, uint32_t n, char letter) {
    const IrValue *x = i->operands[n];
    if (letter == 'x' || letter == 'c' || letter == 'n') return true;
    if (i->op == IR_END_BORROW_OP && made_by(x, IR_STORE_BORROW_OP)) return true;
    if (letter == 'a') return x->is_addr || VF_BAD(v, "operand %u must be an address", n);
    if (x->is_addr) return VF_BAD(v, "operand %u must be an object", n);
    if (x->own == IR_NONE) return true;
    if (letter == 't') return VF_BAD(v, "operand %u must be trivial", n);
    if (letter == 'o' && x->own != IR_OWNED) return VF_BAD(v, "operand %u must be owned", n);
    if (x->own == IR_UNOWNED && !takes_unowned(i->op)) return VF_BAD(v, "operand %u is unowned and must be copied", n);
    return true;
}

static bool operands(Vf *v, const IrInst *i, const char *pattern, uint32_t count) {
    if (!ir_letters_fit(pattern, count)) return VF_BAD(v, "%u operands do not fit \"%s\"", count, pattern);
    for (uint32_t n = 0; n < count; n++)
        if (!operand(v, i, n, ir_letter(pattern, n, count))) return false;
    return true;
}

/* ---- Results by letter ---- */

/* Ownership that is handed on by the operands with letter f. False: they contradict. */
static bool forwarded(const IrInst *i, const char *pattern, uint32_t count, IrOwn *out) {
    *out = IR_NONE;
    for (uint32_t n = 0; n < count; n++) {
        IrOwn own = i->operands[n]->own;
        bool forwards = ir_letter(pattern, n, count) == 'f' ||
                        (n == 0 && (i->op == IR_MARK_UNINIT_OP || i->op == IR_CHECK_NONCOPYABLE_OP ||
                                    i->op == IR_DROP_DEINIT_OP));
        if (own == IR_NONE || !forwards) continue;
        if (*out != IR_NONE && *out != own) return false;
        *out = own;
    }
    return true;
}

/* A value without ownership may be of a type that has it: Optional.none is one. Then nothing is owed. */
static bool made_from_nothing(const IrInst *i) {
    if (!i->operand_count) return false;
    for (uint32_t n = 0; n < i->operand_count; n++) if (i->operands[n]->own != IR_NONE) return false;
    return true;
}

static bool own_is(Vf *v, const IrInst *i, const IrValue *r, IrOwn wanted) {
    const VfType *t = vf_type(v, r->ty);
    if (!t) return false;
    if (t->is.trivial) wanted = IR_NONE;
    if (r->own == wanted) return true;
    if (r->own == IR_NONE && made_from_nothing(i)) return true;
    return VF_BAD(v, "result %u has the wrong ownership", r->index);
}

static bool token(Vf *v, const IrValue *r) {
    return (!r->is_addr && r->own == IR_NONE && is_builtin(r->ty, "SILToken")) || VF_BAD(v, "result %u must be a token", r->index);
}

static bool result(Vf *v, const IrInst *i, const IrValue *r, char letter, IrOwn forward) {
    if (letter == 'x' || letter == 'c') return true;
    if (letter == 'f' && i->operand_count && i->operands[0]->is_addr)      /* a mark on an address */
        return r->is_addr || VF_BAD(v, "result %u must be an address", r->index);
    if (letter == 'a') return r->is_addr || VF_BAD(v, "result %u must be an address", r->index);
    if (r->is_addr) return VF_BAD(v, "result %u must be an object", r->index);
    switch (letter) {
    case 'k': return token(v, r);
    case 't': return r->own == IR_NONE || VF_BAD(v, "result %u must be without ownership", r->index);
    case 'o': return own_is(v, i, r, IR_OWNED);
    case 'g': case 'p': return own_is(v, i, r, IR_GUARANTEED);
    case 'u': return own_is(v, i, r, IR_UNOWNED);
    default: return own_is(v, i, r, forward);
    }
}

static bool results(Vf *v, const IrInst *i, const char *pattern, uint32_t own_count) {
    const char *letters = ir_op_info[i->op].results;
    if (!ir_letters_fit(letters, i->result_count))
        return VF_BAD(v, "%u results do not fit \"%s\"", i->result_count, letters);
    IrOwn forward;
    if (!forwarded(i, pattern, own_count, &forward)) return VF_BAD(v, "operands of different ownership are joined");
    for (uint32_t n = 0; n < i->result_count; n++)
        if (!result(v, i, i->results[n], ir_letter(letters, n, i->result_count), forward)) return false;
    return true;
}

/* ---- Pieces that many operations share ---- */

#define OPTY(n) (i->operands[n]->ty)
#define RTY(n) (i->results[n]->ty)

static bool same(Vf *v, const Ty *a, const Ty *b, const char *what) {
    return a == b || VF_BAD(v, "%s: the types differ", what);
}
static bool fit(Vf *v, const Ty *formal, const Ty *actual, const char *what) {
    return vf_fits(v, formal, actual) || VF_BAD(v, "%s: the type does not fit", what);
}
static bool a_builtin(Vf *v, const Ty *t, const char *name, const char *what) {
    return is_builtin(t, name) || VF_BAD(v, "%s must be Builtin.%s", what, name);
}

/* Exactly one of the flags in `choice`, and none outside `choice | also`. */
static bool one_flag(Vf *v, const IrInst *i, uint32_t choice, uint32_t also) {
    uint32_t f = i->at.flags & ~(uint32_t)IR_F_IMPLICIT, chosen = f & choice;
    if (f & ~(choice | also)) return VF_BAD(v, "a flag that has no meaning here");
    return (chosen && !(chosen & (chosen - 1))) || VF_BAD(v, "exactly one way must be given");
}

static bool trivial_flag(Vf *v, const IrInst *i, const Ty *t) {
    const VfType *f = vf_type(v, t);
    if (!f) return false;
    return f->is.trivial == ((i->at.flags & IR_F_TRIVIAL) != 0) || VF_BAD(v, "the flag for trivial does not match the type");
}

/* In raw IR a copy of a noncopyable value stands for a use that is still to be judged. */
static bool copyable(Vf *v, const Ty *t) {
    const VfType *f = vf_type(v, t);
    return f && (f->is.copyable || v->f->stage == IR_RAW || VF_BAD(v, "a copy of a type that cannot be copied"));
}

/* The type of a member as declared, in a value of type `base`. NULL after a refusal. */
static const Ty *member_type(Vf *v, const Ty *base, const Dcl *d) {
    const Ty *t = ir_held_type(v->cx, base, d, v->f->generics);
    if (ty_known(t)) return t;
    VF_UNKNOWN(v, "type of a member");
    return NULL;
}

static bool member(Vf *v, const Ty *base, const Dcl *d, const Ty *actual, DclKind kind) {
    if (d->kind != kind || !ty_decl(base) || dcl_nominal(v->cx, d) != ty_decl(base))
        return VF_BAD(v, "the declaration is not a member of the operand's type");
    const Ty *t = member_type(v, base, d);
    return t && fit(v, t, actual, "member");
}

/* ---- Memory ---- */

static bool load_op(Vf *v, const IrInst *i) {
    const IrValue *r = i->results[0];
    if (!one_flag(v, i, IR_F_TAKE | IR_F_COPY | IR_F_TRIVIAL, 0) || !same(v, OPTY(0), r->ty, "load")) return false;
    if (r->is_addr) return VF_BAD(v, "load gives an object");
    if (!trivial_flag(v, i, r->ty)) return false;
    if ((i->at.flags & IR_F_COPY) && !copyable(v, r->ty)) return false;
    return own_is(v, i, r, IR_OWNED) && (r->own == IR_OWNED || (i->at.flags & IR_F_TRIVIAL) || VF_BAD(v, "load must give an owned value"));
}

/* A value without an owner, as an enum case without payload, may be stored as a trivial one whatever its type. */
static bool store_op(Vf *v, const IrInst *i) {
    if (!one_flag(v, i, IR_F_INIT | IR_F_ASSIGN | IR_F_TRIVIAL, 0) || !same(v, OPTY(0), OPTY(1), "store")) return false;
    return ((i->at.flags & IR_F_TRIVIAL) && i->operands[0]->own == IR_NONE) || trivial_flag(v, i, OPTY(0));
}

static bool copy_addr_op(Vf *v, const IrInst *i) {
    if (i->at.flags & ~(uint32_t)(IR_F_TAKE | IR_F_INIT | IR_F_IMPLICIT)) return VF_BAD(v, "a flag that has no meaning here");
    return same(v, OPTY(0), OPTY(1), "copy_addr") && ((i->at.flags & IR_F_TAKE) || copyable(v, OPTY(0)));
}

static bool mark_uninit_op(Vf *v, const IrInst *i) {
    const IrValue *x = i->operands[0], *r = i->results[0];
    if (i->at.number > IR_UNINIT_OUT) return VF_BAD(v, "unknown kind of memory");
    if (!same(v, x->ty, r->ty, "mark_uninit")) return false;
    if (x->is_addr) return true;
    const VfType *t = vf_type(v, x->ty);
    return t && ((t->is.single_ref && x->own == IR_OWNED) || VF_BAD(v, "only an address or an owned class instance can be marked"));
}

static bool ref_storage_op(Vf *v, const IrInst *i, const Ty *storage, const Ty *value) {
    if (!ty_is(storage, TY_REF)) return VF_BAD(v, "the memory holds no weak or unowned reference");
    if (i->op == IR_STORE_REF_OP && !one_flag(v, i, IR_F_INIT | IR_F_ASSIGN, 0)) return false;
    return fit(v, storage->as.ref.type, value, "reference storage");
}

/* The kind of ownership is stated; the types stay. */
static bool ownership_op(Vf *v, const IrInst *i) {
    const IrValue *r = i->results[0];
    if (i->at.number > IR_UNOWNED) return VF_BAD(v, "unknown kind of ownership");
    if (r->is_addr) return VF_BAD(v, "the result must be an object");
    return same(v, OPTY(0), r->ty, "conversion") && own_is(v, i, r, (IrOwn)i->at.number);
}

static bool store_borrow_op(Vf *v, const IrInst *i) {
    return same(v, OPTY(0), OPTY(1), "store_borrow") && same(v, OPTY(1), RTY(0), "store_borrow") &&
           (made_by(i->operands[1], IR_ALLOC_STACK_OP) || VF_BAD(v, "the memory must be an alloc_stack"));
}

static bool unowned_op(Vf *v, const Ty *storage, const Ty *object) {
    if (!ty_is(storage, TY_REF) || storage->as.ref.kind != TY_REF_UNOWNED) return VF_BAD(v, "the type is no unowned reference");
    return fit(v, storage->as.ref.type, object, "unowned reference");
}

static bool index_op(Vf *v, const IrInst *i) {
    return same(v, OPTY(0), RTY(0), "index") && (ty_is(OPTY(1), TY_BUILTIN) || VF_BAD(v, "the index must be a builtin integer"));
}

static bool memory_op(Vf *v, const IrInst *i) {
    switch (i->op) {
    case IR_ALLOC_STACK_OP: return same(v, i->at.ty, RTY(0), "alloc_stack");
    case IR_ALLOC_BOX_OP: return same(v, i->at.ty2, RTY(0), "alloc_box") && a_builtin(v, RTY(0), "NativeObject", "a box");
    case IR_PROJECT_BOX_OP: return same(v, i->at.ty, RTY(0), "project_box") && a_builtin(v, OPTY(0), "NativeObject", "a box");
    case IR_DEALLOC_BOX_OP: return a_builtin(v, OPTY(0), "NativeObject", "a box");
    case IR_ALLOC_REF_OP: case IR_ALLOC_REF_DYNAMIC_OP: return fit(v, i->at.ty, RTY(0), "new object");
    case IR_DEALLOC_PARTIAL_REF_OP: return ty_is(OPTY(1), TY_METATYPE) || VF_BAD(v, "operand 1 must be a metatype");
    case IR_LOAD_OP: return load_op(v, i);
    case IR_LOAD_BORROW_OP: return same(v, OPTY(0), RTY(0), "load_borrow");
    case IR_STORE_OP: return store_op(v, i);
    case IR_ASSIGN_OP: return same(v, OPTY(0), OPTY(1), "assign");
    case IR_MARK_UNINIT_OP: return mark_uninit_op(v, i);
    case IR_COPY_ADDR_OP: return copy_addr_op(v, i);
    case IR_BEGIN_ACCESS_OP:
        return same(v, OPTY(0), RTY(0), "begin_access") && (i->at.number <= IR_ACCESS_DEINIT || VF_BAD(v, "unknown kind of access"));
    case IR_LOAD_REF_OP: return ref_storage_op(v, i, OPTY(0), RTY(0));
    case IR_STORE_REF_OP: return ref_storage_op(v, i, OPTY(1), OPTY(0));
    case IR_INIT_FLAG_SET_OP: return (is_bool(OPTY(0)) && is_bool(OPTY(1))) || VF_BAD(v, "a drop flag is a Builtin.Int1");
    case IR_INIT_FLAG_GET_OP: return (is_bool(OPTY(0)) && is_bool(RTY(0))) || VF_BAD(v, "a drop flag is a Builtin.Int1");
    case IR_STORE_BORROW_OP: return store_borrow_op(v, i);
    case IR_UNCHECKED_OWNERSHIP_OP: return ownership_op(v, i);
    case IR_REF_TO_UNOWNED_OP: return same(v, i->at.ty, RTY(0), "result") && unowned_op(v, RTY(0), OPTY(0));
    case IR_COPY_UNOWNED_OP: return unowned_op(v, OPTY(0), RTY(0));
    case IR_CHECK_NONCOPYABLE_OP:
        return same(v, OPTY(0), RTY(0), "mark") && (i->at.number <= IR_MOVE_INIT || VF_BAD(v, "unknown kind of check"));
    case IR_INDEX_ADDR_OP: case IR_INDEX_RAW_POINTER_OP: return index_op(v, i);
    default: return true;
    }
}

/* ---- Ownership, constants ---- */

static bool constant_op(Vf *v, const IrInst *i) {
    switch (i->op) {
    case IR_COPY_VALUE_OP: return same(v, OPTY(0), RTY(0), "copy_value") && copyable(v, OPTY(0));
    case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP: case IR_MARK_DEPENDENCE_OP: case IR_COPY_BLOCK_OP: case IR_DROP_DEINIT_OP:
        return same(v, OPTY(0), RTY(0), "result");
    case IR_IS_UNIQUE_OP: case IR_HAS_SYSTEM_VERSION_OP: return a_builtin(v, RTY(0), "Int1", "the result");
    case IR_DESTROY_NOT_ESCAPED_OP: return a_builtin(v, RTY(0), "Int1", "the result") && (i->at.number < 2 || VF_BAD(v, "unknown kind of closure"));
    case IR_INTEGER_LITERAL_OP:
        if (!i->at.text.len) return VF_BAD(v, "a number without digits");
        return same(v, i->at.ty, RTY(0), "literal") && (ty_is(RTY(0), TY_BUILTIN) || VF_BAD(v, "a literal has a builtin type"));
    case IR_FLOAT_LITERAL_OP:
        return same(v, i->at.ty, RTY(0), "literal") && (ty_is(RTY(0), TY_BUILTIN) || VF_BAD(v, "a literal has a builtin type"));
    case IR_STRING_LITERAL_OP: return a_builtin(v, RTY(0), "RawPointer", "the result");
    case IR_FUNCTION_REF_OP: return is_lfunc(RTY(0), i->at.func->sig) || VF_BAD(v, "the type is not that of the function");
    case IR_GLOBAL_ADDR_OP: case IR_GLOBAL_INIT_ADDR_OP: return fit(v, i->at.global->ty, RTY(0), "global");
    case IR_METATYPE_OP:
        return fit(v, i->at.ty, RTY(0), "metatype") && (i->at.number == (uint64_t)RTY(0)->meta || VF_BAD(v, "another representation than stated"));
    case IR_VALUE_METATYPE_OP: case IR_EXISTENTIAL_METATYPE_OP: case IR_UNDEF_OP: return fit(v, i->at.ty, RTY(0), "result");
    default: return true;
    }
}

/* ---- Structs, tuples, enums, classes ---- */

/* `make`: the parts are operands and i->at.ty the whole; else operand 0 is the whole and the parts are results. */
static bool parts_of_struct(Vf *v, const IrInst *i, bool make) {
    const Ty *whole = make ? i->at.ty : OPTY(0);
    IrValue *const *parts = make ? i->operands : i->results;
    uint32_t count = make ? i->operand_count : i->result_count;
    DclList fields;
    if (!ty_decl(whole) || ty_decl(whole)->kind != DCL_STRUCT) return VF_BAD(v, "the type is no struct");
    if (!dcl_fields(v->cx, ty_decl(whole), &fields)) return VF_UNKNOWN(v, "fields of a struct");
    if (fields.count != count) return VF_BAD(v, "%u parts for %u fields", count, fields.count);
    for (uint32_t n = 0; n < count; n++) {
        const Ty *t = member_type(v, whole, fields.items[n]);
        if (!t || !fit(v, t, parts[n]->ty, "field")) return false;
    }
    return !make || same(v, whole, RTY(0), "struct");
}

static bool parts_of_tuple(Vf *v, const IrInst *i, bool make) {
    const Ty *whole = make ? i->at.ty : OPTY(0);
    IrValue *const *parts = make ? i->operands : i->results;
    uint32_t count = make ? i->operand_count : i->result_count;
    if (!ty_is(whole, TY_TUPLE)) return VF_BAD(v, "the type is no tuple");
    if (whole->as.tuple.count != count) return VF_BAD(v, "%u parts for %u elements", count, whole->as.tuple.count);
    for (uint32_t n = 0; n < count; n++)
        if (!same(v, whole->as.tuple.elems[n].type, parts[n]->ty, "element")) return false;
    return !make || same(v, whole, RTY(0), "tuple");
}

static bool element(Vf *v, const IrInst *i) {
    const Ty *t = OPTY(0);
    if (!ty_is(t, TY_TUPLE) || i->at.index >= t->as.tuple.count) return VF_BAD(v, "there is no such element");
    return same(v, t->as.tuple.elems[i->at.index].type, RTY(0), "element");
}

/* What a case holds: *out NULL: nothing. An indirect one holds a box. */
static bool payload(Vf *v, const Ty *e, const Dcl *c, const Ty **out) {
    *out = NULL;
    if (!ty_decl(e) || ty_decl(e)->kind != DCL_ENUM) return VF_BAD(v, "the type is no enum");
    if (!c || c->kind != DCL_CASE || dcl_nominal(v->cx, c) != ty_decl(e)) return VF_BAD(v, "the case belongs to another type");
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(v->cx, c, &params, &count)) return VF_UNKNOWN(v, "payload of a case");
    if (!count) return true;
    if ((c->flags | ty_decl(e)->flags) & DCL_F_INDIRECT) *out = ty_builtin(v->cx, "NativeObject");
    else *out = member_type(v, e, c);
    return *out != NULL;
}

static bool payload_op(Vf *v, const IrInst *i, const Ty *e, const Ty *actual) {
    const Ty *t;
    if (!payload(v, e, i->at.decl, &t)) return false;
    if (!t != !actual) return VF_BAD(v, "the case has %s payload", t ? "a" : "no");
    return !t || fit(v, t, actual, "payload");
}

static bool a_case(Vf *v, const IrInst *i, const Ty *e) {
    const Ty *t;
    return payload(v, e, i->at.decl, &t);
}

/* Each case once, and one for every value. */
static bool cases(Vf *v, const IrInst *i, const Ty *e) {
    IrMap seen = {.arena = v->arena};
    bool rest = false;
    for (uint32_t n = 0; n < i->at.case_count; n++) {
        const IrCase *c = &i->at.cases[n];
        const Ty *t;
        if (c->is_default) {
            if (rest) return VF_BAD(v, "two defaults");
            rest = true;
            continue;
        }
        if (!payload(v, e, c->decl, &t)) return false;
        if (id_map_get(&seen, c->decl) != ID_MAP_NONE) return VF_BAD(v, "a case comes twice");
        id_map_put(&seen, c->decl, n);
    }
    DclList all;
    if (rest) return true;
    if (!dcl_cases(v->cx, ty_decl(e), &all)) return VF_UNKNOWN(v, "cases of an enum");
    return seen.count == all.count || VF_BAD(v, "cases are missing and there is no default");
}

static bool select_op(Vf *v, const IrInst *i) {
    if (i->at.case_count != i->operand_count - 1) return VF_BAD(v, "one choice for each case is needed");
    for (uint32_t n = 1; n < i->operand_count; n++)
        if (!same(v, OPTY(n), RTY(0), "choice")) return false;
    return same(v, i->at.ty, RTY(0), "select") && cases(v, i, OPTY(0));
}

/* The field may be that of a superclass. */
static bool class_field(Vf *v, const IrInst *i) {
    const Dcl *cls = ty_decl(OPTY(0));
    if (!ty_is_class(v->cx, OPTY(0), v->f->generics)) return VF_BAD(v, "operand 0 is no class instance");
    if (i->at.decl->kind != DCL_VAR || !cls) return VF_BAD(v, "the declaration is no property");
    const Ty *t = OPTY(0);
    while (ty_decl(t) != dcl_nominal(v->cx, i->at.decl)) {
        t = ty_superclass(v->cx, t, v->f->generics);
        if (!t) return VF_BAD(v, "the property belongs to another class");
        if (!ty_known(t)) return VF_UNKNOWN(v, "superclass");
    }
    t = member_type(v, t, i->at.decl);
    return t && fit(v, t, RTY(0), "property");
}

static bool value_op(Vf *v, const IrInst *i) {
    switch (i->op) {
    case IR_STRUCT_OP: return parts_of_struct(v, i, true);
    case IR_DESTRUCTURE_STRUCT_OP: return parts_of_struct(v, i, false);
    case IR_TUPLE_OP: return parts_of_tuple(v, i, true);
    case IR_DESTRUCTURE_TUPLE_OP: return parts_of_tuple(v, i, false);
    case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_ELEMENT_ADDR_OP: return member(v, OPTY(0), i->at.decl, RTY(0), DCL_VAR);
    case IR_TUPLE_EXTRACT_OP: case IR_TUPLE_ELEMENT_ADDR_OP: return element(v, i);
    case IR_ENUM_OP:
        return same(v, i->at.ty, RTY(0), "enum") && payload_op(v, i, i->at.ty, i->operand_count ? OPTY(0) : NULL);
    case IR_INIT_ENUM_DATA_ADDR_OP: case IR_TAKE_ENUM_DATA_ADDR_OP: case IR_UNCHECKED_ENUM_DATA_OP: case IR_ENUM_DATA_ADDR_OP:
        return payload_op(v, i, OPTY(0), RTY(0));
    case IR_INJECT_ENUM_ADDR_OP: return a_case(v, i, OPTY(0));
    case IR_SELECT_ENUM_OP: case IR_SELECT_ENUM_ADDR_OP: return select_op(v, i);
    case IR_REF_ELEMENT_ADDR_OP: return class_field(v, i);
    case IR_REF_TAIL_ADDR_OP: return same(v, i->at.ty, RTY(0), "tail");
    default: return true;
    }
}

/* ---- Calls ---- */

/* An object or address given for a slot of a signature. */
static bool argument(Vf *v, const IrSlotTy *slot, const IrValue *x, uint32_t n) {
    if (x->is_addr != ir_conv_is_addr(slot->conv)) return VF_BAD(v, "argument %u must be an %s", n, x->is_addr ? "object" : "address");
    if (x->ty != slot->ty) return VF_BAD(v, "argument %u has another type than the parameter", n);
    if (x->is_addr || x->own == IR_NONE) return true;
    if (slot->conv == IR_IN_OWNED && x->own != IR_OWNED) return VF_BAD(v, "argument %u must be owned", n);
    return x->own != IR_UNOWNED || VF_BAD(v, "argument %u is unowned and must be copied", n);
}

static IrOwn result_own(IrConv c) {
    switch (c) {
    case IR_OUT_OWNED: case IR_OUT_AUTORELEASED: return IR_OWNED;
    case IR_OUT_GUARANTEED: return IR_GUARANTEED;
    case IR_OUT_UNOWNED: return IR_UNOWNED;
    default: return IR_NONE;
    }
}

/* Values that come out of a call, one for each result that is no address. */
static bool call_results(Vf *v, const IrInst *i, const IrSlotTy *slots, uint32_t slot_count, IrValue *const *got, uint32_t count) {
    uint32_t n = 0;
    for (uint32_t s = 0; s < slot_count; s++) {
        const IrSlotTy *slot = &slots[s];
        if (ir_conv_is_addr(slot->conv)) continue;
        if (n == count) return VF_BAD(v, "a result of the call is missing");
        if (got[n]->is_addr != ir_conv_is_direct_addr(slot->conv) || got[n]->ty != slot->ty)
            return VF_BAD(v, "result %u of the call has another type", n);
        if (!got[n]->is_addr && !own_is(v, i, got[n], result_own(slot->conv))) return false;
        if (!got[n]->is_addr && got[n]->own == IR_NONE && result_own(slot->conv) != IR_NONE && !vf_type(v, slot->ty)->is.trivial)
            return VF_BAD(v, "result %u of the call has the wrong ownership", n);
        n++;
    }
    return n == count || VF_BAD(v, "more results than the call gives");
}

/* What a yield-once coroutine lends: @in_guaranteed and @inout as addresses, objects as guaranteed parts. */
static bool yielded(Vf *v, const IrInst *i, const IrSig *sig) {
    if (i->result_count != sig->yield_count + 1) return VF_BAD(v, "one result for each yield and a token are needed");
    for (uint32_t n = 0; n < sig->yield_count; n++) {
        const IrSlotTy *slot = &sig->yields[n];
        const IrValue *r = i->results[n];
        if (r->is_addr != ir_conv_is_addr(slot->conv) || r->ty != slot->ty) return VF_BAD(v, "yielded value %u has another type", n);
        if (!r->is_addr && !own_is(v, i, r, slot->conv == IR_IN_OWNED ? IR_OWNED : IR_GUARANTEED)) return false;
    }
    return true;
}

static bool call_flags(Vf *v, const IrInst *i, const IrSig *sig) {
    uint32_t f = i->at.flags;
    if (f & ~(uint32_t)(IR_F_AWAIT | IR_F_NOTHROW | IR_F_IMPLICIT)) return VF_BAD(v, "a flag that has no meaning here");
    if (((f & IR_F_AWAIT) != 0) != sig->async) return VF_BAD(v, "the flag for await does not match the callee");
    if (i->op == IR_TRY_APPLY_OP) {
        if (!sig->error) return VF_BAD(v, "try_apply of a function that does not throw");
        if (f & IR_F_NOTHROW) return VF_BAD(v, "try_apply cannot say that nothing is thrown");
    } else if (((f & IR_F_NOTHROW) != 0) != (sig->error != NULL)) {
        return VF_BAD(v, sig->error ? "the error of the call is ignored" : "nothing to be thrown, but the flag says so");
    }
    if ((i->op == IR_BEGIN_APPLY_OP) != (sig->coro != IR_CORO_NONE)) return VF_BAD(v, "begin_apply is for coroutines and only for them");
    return true;
}

static bool call_op(Vf *v, const IrInst *i) {
    const IrSig *sig = ir_call_sig(v->cx, i, v->f->generics);
    if (!sig) return VF_BAD(v, "operand 0 is no function, or the substitutions are not for it");
    uint32_t count = i->operand_count - 1, first = ir_sig_first_param(sig), out = 0;
    if (count != first + sig->param_count) return VF_BAD(v, "%u arguments for %u parameters", count, first + sig->param_count);
    if (!call_flags(v, i, sig)) return false;
    for (uint32_t r = 0; r < sig->result_count; r++)
        if (ir_conv_is_addr(sig->results[r].conv)) {
            if (!argument(v, &sig->results[r], i->operands[1 + out], out)) return false;
            out++;
        }
    if (ir_sig_error_addr(sig) && !argument(v, sig->error, i->operands[1 + out], out)) return false;
    for (uint32_t p = 0; p < sig->param_count; p++)
        if (!argument(v, &sig->params[p], i->operands[1 + first + p], first + p)) return false;
    if (i->op == IR_APPLY_OP) return call_results(v, i, sig->results, sig->result_count, i->results, i->result_count);
    return i->op != IR_BEGIN_APPLY_OP || yielded(v, i, sig);
}

static bool capture(Vf *v, const IrInst *i, const IrSlotTy *slot, const IrValue *x, uint32_t n) {
    if (x->is_addr != ir_conv_is_addr(slot->conv)) return VF_BAD(v, "capture %u must be an %s", n, x->is_addr ? "object" : "address");
    if (x->ty != slot->ty) return VF_BAD(v, "capture %u has another type than the parameter", n);
    if (x->is_addr || x->own == IR_NONE || x->own == IR_OWNED) return true;
    return (x->own == IR_GUARANTEED && (i->at.flags & IR_F_ON_STACK)) || VF_BAD(v, "capture %u must be owned", n);
}

static bool same_slots(const IrSlotTy *a, uint32_t a_count, const IrSlotTy *b, uint32_t b_count) {
    if (a_count != b_count) return false;
    for (uint32_t n = 0; n < a_count; n++) if (a[n].ty != b[n].ty || a[n].conv != b[n].conv) return false;
    return true;
}

static bool partial_apply_op(Vf *v, const IrInst *i) {
    const IrSig *sig = ir_call_sig(v->cx, i, v->f->generics), *made = i->at.sig;
    const IrValue *r = i->results[0];
    uint32_t first = ir_first_capture(i);
    if (!sig) return VF_BAD(v, "operand 0 is no function, or the substitutions are not for it");
    if (!is_lfunc(r->ty, made)) return VF_BAD(v, "the type is not the stated signature");
    if (made->erased_iso != ((i->at.flags & IR_F_ISOLATED_ANY) != 0)) return VF_BAD(v, "isolation and signature do not match");
    if (i->operand_count < first) return VF_BAD(v, "the isolation is missing");
    if (made->noescape != ((i->at.flags & IR_F_ON_STACK) != 0)) return VF_BAD(v, "a closure on the stack and only such a one cannot escape");
    uint32_t count = i->operand_count - first;
    if (count > sig->param_count || made->param_count != sig->param_count - count) return VF_BAD(v, "captures and parameters do not add up");
    for (uint32_t p = 0; p < made->param_count; p++)
        if (made->params[p].ty != sig->params[p].ty || made->params[p].conv != sig->params[p].conv)
            return VF_BAD(v, "parameter %u changes", p);
    if (!same_slots(made->results, made->result_count, sig->results, sig->result_count)) return VF_BAD(v, "the results change");
    if (!same_slots(made->error, made->error != NULL, sig->error, sig->error != NULL)) return VF_BAD(v, "the error changes");
    for (uint32_t n = 0; n < count; n++)
        if (!capture(v, i, ir_capture_slot(sig, n, count), i->operands[first + n], n)) return false;
    if (made->async != sig->async) return VF_BAD(v, "async changes");
    return r->own == (made->noescape ? IR_NONE : IR_OWNED) || VF_BAD(v, "the closure has the wrong ownership");
}

static bool builtin_op(Vf *v, const IrInst *i) {
    IrBuiltin id = ir_find_builtin(i->at.text);
    if (id == IR_BI_NONE) return VF_UNKNOWN(v, "a builtin function without a row");
    const IrBuiltinInfo *b = &ir_builtins[id];
    if (b->who == IR_BI_LOWER) return VF_BAD(v, "lowering should have replaced this builtin function");
    if (sv_eq_cstr(sv_from_cstr(b->operands), "?")) return VF_UNKNOWN(v, "ownership of a builtin function");
    if (!operands(v, i, b->operands, i->operand_count)) return false;
    if (!ir_letters_fit(b->results, i->result_count)) return VF_BAD(v, "%u results do not fit \"%s\"", i->result_count, b->results);
    for (uint32_t n = 0; n < i->result_count; n++) {
        const IrValue *r = i->results[n];
        IrOwn own = ir_letter(b->results, n, i->result_count) == 'o' ? IR_OWNED : IR_NONE;
        if (r->is_addr || !own_is(v, i, r, own)) return r->is_addr ? VF_BAD(v, "result %u must be an object", n) : false;
    }
    return true;
}

static bool function_op(Vf *v, const IrInst *i) {
    switch (i->op) {
    case IR_APPLY_OP: case IR_TRY_APPLY_OP: case IR_BEGIN_APPLY_OP: return call_op(v, i);
    case IR_PARTIAL_APPLY_OP: return partial_apply_op(v, i);
    case IR_BUILTIN_OP: return builtin_op(v, i);
    case IR_THIN_TO_THICK_OP: case IR_CONVERT_FUNCTION_OP: case IR_CONVERT_ESCAPE_OP:
        if (!ty_is(OPTY(0), TY_LFUNC)) return VF_BAD(v, "operand 0 is no function");
        if (i->op == IR_CONVERT_ESCAPE_OP && !i->at.sig->noescape) return VF_BAD(v, "the result can still escape");
        if (OPTY(0)->as.lfunc->param_count != i->at.sig->param_count) return VF_BAD(v, "the number of parameters changes");
        if (OPTY(0)->as.lfunc->result_count != i->at.sig->result_count) return VF_BAD(v, "the number of results changes");
        if (OPTY(0)->as.lfunc->async != i->at.sig->async) return VF_BAD(v, "async changes");
        return is_lfunc(RTY(0), i->at.sig) || VF_BAD(v, "the type is not the stated signature");
    case IR_WITNESS_METHOD_OP:
        if (i->at.conf_count != 1 || i->at.confs[0]->type != i->at.ty) return VF_BAD(v, "one conformance of the type is needed");
        return is_lfunc(RTY(0), i->at.sig) || VF_BAD(v, "the type is not the stated signature");
    case IR_CLASS_METHOD_OP: case IR_SUPER_METHOD_OP: case IR_OBJC_METHOD_OP: case IR_OBJC_SUPER_METHOD_OP:
        return is_lfunc(RTY(0), i->at.sig) || VF_BAD(v, "the type is not the stated signature");
    default: return true;
    }
}

/* ---- Existentials and casts ---- */

static bool open_op(Vf *v, const IrInst *i) {
    if (!ty_is(i->at.ty, TY_OPENED)) return VF_BAD(v, "the type must be an opened one");
    return fit(v, i->at.ty->as.opened.exist, OPTY(0), "existential") && same(v, i->at.ty, RTY(0), "opened value");
}

static bool cast_op(Vf *v, const IrInst *i) {
    switch (i->op) {
    case IR_OPEN_EXISTENTIAL_ADDR_OP: case IR_OPEN_EXISTENTIAL_REF_OP: case IR_OPEN_ERROR_BOX_OP: return open_op(v, i);
    case IR_INIT_EXISTENTIAL_ADDR_OP:
        if (!ty_is(OPTY(0), TY_EXIST)) return VF_BAD(v, "operand 0 is no existential");
        return same(v, i->at.ty2, RTY(0), "content") && fit(v, i->at.ty, i->at.ty2, "content");
    case IR_DEINIT_EXISTENTIAL_ADDR_OP: return ty_is(OPTY(0), TY_EXIST) || VF_BAD(v, "operand 0 is no existential");
    case IR_INIT_EXISTENTIAL_REF_OP: case IR_INIT_EXISTENTIAL_META_OP: case IR_OPEN_EXISTENTIAL_META_OP:
    case IR_ALLOC_ERROR_BOX_OP: case IR_PROJECT_ERROR_BOX_OP: case IR_UPCAST_OP: case IR_UNCHECKED_REF_CAST_OP:
    case IR_UNCHECKED_ADDR_CAST_OP: case IR_UNCHECKED_BITCAST_OP: case IR_RAW_POINTER_TO_REF_OP: case IR_VALUE_CAST_OP:
    case IR_METATYPE_TO_OBJECT_OP: case IR_THICK_TO_OBJC_META_OP: case IR_OBJC_TO_THICK_META_OP:
        return fit(v, i->at.ty, RTY(0), "result");
    case IR_ADDRESS_TO_POINTER_OP: case IR_REF_TO_RAW_POINTER_OP: return a_builtin(v, RTY(0), "RawPointer", "the result");
    case IR_POINTER_TO_ADDRESS_OP:
        return a_builtin(v, OPTY(0), "RawPointer", "operand 0") && fit(v, i->at.ty, RTY(0), "result");
    case IR_UNCONDITIONAL_CAST_OP: case IR_CHECKED_CAST_ADDR_BR_OP:
        return fit(v, i->at.ty, OPTY(0), "source") && fit(v, i->at.ty2, OPTY(1), "target");
    case IR_UNCONDITIONAL_CAST_REF_OP: return fit(v, i->at.ty, OPTY(0), "source") && fit(v, i->at.ty2, RTY(0), "target");
    case IR_CHECKED_CAST_BR_OP: return fit(v, i->at.ty, OPTY(0), "source");
    default: return true;
    }
}

/* ---- What ends a borrow, an access, a slot or a token must name exactly that ---- */

static bool ends_op(Vf *v, const IrInst *i) {
    const IrValue *x = i->operand_count ? i->operands[0] : NULL;
    switch (i->op) {
    case IR_END_BORROW_OP:
        return x->own == IR_NONE || made_by(x, IR_BEGIN_BORROW_OP) || made_by(x, IR_LOAD_BORROW_OP) ||
               made_by(x, IR_STORE_BORROW_OP) || VF_BAD(v, "operand 0 is no borrow of its own");
    case IR_END_ACCESS_OP: return made_by(x, IR_BEGIN_ACCESS_OP) || VF_BAD(v, "operand 0 is no access");
    case IR_DEALLOC_STACK_OP:
        return made_by(x, IR_ALLOC_STACK_OP) || (made_by(x, IR_PARTIAL_APPLY_OP) && (x->def->at.flags & IR_F_ON_STACK)) ||
               VF_BAD(v, "operand 0 is not on the stack");
    case IR_DEALLOC_PACK_OP: return made_by(x, IR_ALLOC_PACK_OP) || VF_BAD(v, "operand 0 is no pack on the stack");
    case IR_END_APPLY_OP: case IR_ABORT_APPLY_OP:
        return (made_by(x, IR_BEGIN_APPLY_OP) && x->index + 1 == x->def->result_count) || VF_BAD(v, "operand 0 is no token of begin_apply");
    case IR_AWAIT_CONTINUATION_OP: return made_by(x, IR_GET_CONTINUATION_OP) || VF_BAD(v, "operand 0 is no continuation");
    case IR_GET_ASYNC_LET_OP: case IR_TRY_GET_ASYNC_LET_OP: case IR_END_ASYNC_LET_OP:
        return made_by(x, IR_START_ASYNC_LET_OP) || VF_BAD(v, "operand 0 is no token of begin_async_let");
    default: return true;
    }
}

/* ---- Ways out of the function ---- */

static bool returned(Vf *v, const IrSlotTy *slot, const IrValue *x) {
    if (x->is_addr != ir_conv_is_direct_addr(slot->conv) || x->ty != slot->ty)
        return VF_BAD(v, "the returned value has another type than the result");
    if (x->is_addr || x->own == IR_NONE) return true;
    if (x->own == IR_UNOWNED) return VF_BAD(v, "an unowned value must be copied before it is returned");
    return result_own(slot->conv) != IR_OWNED || x->own == IR_OWNED || VF_BAD(v, "the returned value must be owned");
}

static uint32_t direct_results(const IrSig *sig) { return sig->result_count - ir_sig_indirect_results(sig); }

static bool return_op(Vf *v, const IrInst *i) {
    const IrSig *sig = v->f->sig;
    uint32_t direct = direct_results(sig), n = 0;
    if (i->operand_count != direct) return VF_BAD(v, "%u values for %u results", i->operand_count, direct);
    for (uint32_t r = 0; r < sig->result_count; r++)
        if (!ir_conv_is_addr(sig->results[r].conv) && !returned(v, &sig->results[r], i->operands[n++])) return false;
    return true;
}

static bool throw_op(Vf *v, const IrInst *i) {
    const IrSig *sig = v->f->sig;
    if (!sig->error) return VF_BAD(v, "the function does not throw");
    if (ir_sig_error_addr(sig)) return !i->operand_count || VF_BAD(v, "the error goes to memory and is no operand");
    if (i->operand_count != 1) return VF_BAD(v, "the error is missing");
    if (i->operands[0]->is_addr || OPTY(0) != sig->error->ty) return VF_BAD(v, "the error has another type");
    return i->operands[0]->own == IR_OWNED || i->operands[0]->own == IR_NONE || VF_BAD(v, "the error must be owned");
}

static bool yield_op(Vf *v, const IrInst *i) {
    const IrSig *sig = v->f->sig;
    if (sig->coro == IR_CORO_NONE) return VF_BAD(v, "only a coroutine yields");
    if (ir_own_operands(i) != sig->yield_count) return VF_BAD(v, "%u values for %u yields", ir_own_operands(i), sig->yield_count);
    for (uint32_t n = 0; n < sig->yield_count; n++)
        if (!argument(v, &sig->yields[n], i->operands[n], n)) return false;
    return true;
}

static int by_number(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static bool numbers(Vf *v, const IrInst *i) {
    uint64_t *all = ONE_NEW_N(v->arena, uint64_t, i->at.case_count);
    uint32_t count = 0;
    for (uint32_t n = 0; n < i->at.case_count; n++) if (!i->at.cases[n].is_default) all[count++] = i->at.cases[n].number;
    if (count + 1 != i->at.case_count) return VF_BAD(v, "a switch over numbers needs one default");
    qsort(all, count, sizeof *all, by_number);
    for (uint32_t n = 1; n < count; n++) if (all[n] == all[n - 1]) return VF_BAD(v, "a number comes twice");
    return true;
}

static bool switch_op(Vf *v, const IrInst *i) {
    if (i->at.case_count != i->at.succ_count) return VF_BAD(v, "one successor for each case is needed");
    return i->op == IR_SWITCH_VALUE_OP ? numbers(v, i) : cases(v, i, OPTY(0));
}

static bool control_op(Vf *v, const IrInst *i) {
    switch (i->op) {
    case IR_COND_FAIL_OP: case IR_COND_BR_OP: return a_builtin(v, OPTY(0), "Int1", "the condition");
    case IR_SWITCH_ENUM_OP: case IR_SWITCH_ENUM_ADDR_OP: case IR_SWITCH_VALUE_OP: return switch_op(v, i);
    case IR_RETURN_OP: return return_op(v, i);
    case IR_THROW_OP: return throw_op(v, i);
    case IR_YIELD_OP: return yield_op(v, i);
    case IR_UNWIND_OP: return v->f->sig->coro != IR_CORO_NONE || VF_BAD(v, "only a coroutine unwinds");
    default: return true;
    }
}

/* ---- One instruction ---- */

static bool stage(Vf *v, const IrInst *i) {
    uint32_t flags = ir_op_info[i->op].flags;
    if ((flags & IR_OPF_RAW) && v->f->stage != IR_RAW) return VF_BAD(v, "only allowed before the initialization pass");
    if ((flags & IR_OPF_LATE) && v->f->stage == IR_RAW) return VF_BAD(v, "only allowed after the initialization pass");
    if (ir_may_suspend(i) && !v->f->sig->async) return VF_BAD(v, "only an async function can suspend");
    return true;
}

bool vf_op(Vf *v, const IrInst *i) {
    uint32_t own = ir_own_operands(i);
    const char *pattern = ir_op_info[i->op].operands;
    return stage(v, i) && attributes(v, i) && operands(v, i, pattern, own) && results(v, i, pattern, own) &&
           memory_op(v, i) && constant_op(v, i) && value_op(v, i) && function_op(v, i) && cast_op(v, i) && ends_op(v, i) &&
           control_op(v, i);
}

/* ---- Successors ---- */

static bool wanted_successors(const IrInst *i, uint32_t *count) {
    switch (i->op) {
    case IR_BR_OP: *count = 1; return true;
    case IR_AWAIT_CONTINUATION_OP: *count = i->at.flags & IR_F_THROWS ? 2 : 1; return true;
    case IR_SWITCH_ENUM_OP: case IR_SWITCH_ENUM_ADDR_OP: case IR_SWITCH_VALUE_OP: return false;
    default: *count = 2; return true;
    }
}

bool vf_implicit_params(Vf *v, const IrInst *i, uint32_t s, uint32_t *count) {
    const IrSig *sig;
    const Ty *t;
    *count = 0;
    switch (i->op) {
    case IR_SWITCH_ENUM_OP:
        *count = 1;
        if (i->at.cases[s].is_default) return true;
        if (!payload(v, OPTY(0), i->at.cases[s].decl, &t)) return false;
        *count = t != NULL;
        return true;
    case IR_TRY_APPLY_OP:
        sig = ir_call_sig(v->cx, i, v->f->generics);
        *count = !s ? direct_results(sig) : !ir_sig_error_addr(sig);
        return true;
    case IR_CHECKED_CAST_BR_OP: *count = 1; return true;
    case IR_DYNAMIC_METHOD_BR_OP: *count = !s; return true;
    case IR_AWAIT_CONTINUATION_OP: case IR_TRY_GET_ASYNC_LET_OP: *count = s; return true;
    default: return true;
    }
}

/* The parameter that a terminator fills with a value of `formal`, forwarding `own`. */
static bool implicit_param(Vf *v, const IrValue *p, const Ty *formal, IrOwn own) {
    const VfType *t = vf_type(v, p->ty);
    if (!t) return false;
    if (p->is_addr || !vf_fits(v, formal, p->ty)) return VF_BAD(v, "parameter %u of a successor has another type", p->index);
    if (t->is.trivial) own = IR_NONE;
    return p->own == own || VF_BAD(v, "parameter %u of a successor has the wrong ownership", p->index);
}

static bool switch_edge(Vf *v, const IrInst *i, uint32_t s) {
    const IrValue *x = i->operands[0];
    const Ty *t = x->ty;
    if (!i->at.cases[s].is_default && !payload(v, x->ty, i->at.cases[s].decl, &t)) return false;
    return !t || implicit_param(v, i->at.succs[s].block->params.items[0], t, x->own);
}

static bool call_edge(Vf *v, const IrInst *i, uint32_t s, uint32_t implicit) {
    const IrSig *sig = ir_call_sig(v->cx, i, v->f->generics);
    const IrBlock *to = i->at.succs[s].block;
    if (!s) return call_results(v, i, sig->results, sig->result_count, to->params.items, implicit);
    return !implicit || implicit_param(v, to->params.items[0], sig->error->ty, IR_OWNED);
}

static bool implicit_edge(Vf *v, const IrInst *i, uint32_t s, uint32_t implicit) {
    IrValue *const *p = i->at.succs[s].block->params.items;
    switch (i->op) {
    case IR_SWITCH_ENUM_OP: return switch_edge(v, i, s);
    case IR_TRY_APPLY_OP: return call_edge(v, i, s, implicit);
    case IR_CHECKED_CAST_BR_OP: return implicit_param(v, p[0], s ? i->at.ty : i->at.ty2, IR_OWNED);
    case IR_DYNAMIC_METHOD_BR_OP:
        return s || (!p[0]->is_addr && p[0]->own == IR_NONE && is_lfunc(p[0]->ty, i->at.sig)) || VF_BAD(v, "the first successor takes the method");
    case IR_AWAIT_CONTINUATION_OP: case IR_TRY_GET_ASYNC_LET_OP:
        return !s || (!p[0]->is_addr && p[0]->own == IR_OWNED && ty_is(p[0]->ty, TY_EXIST)) || VF_BAD(v, "the second successor takes the error");
    default: return true;
    }
}

static bool forwarded_arg(Vf *v, const IrValue *x, const IrValue *p) {
    if (x->ty != p->ty || x->is_addr != p->is_addr) return VF_BAD(v, "an argument has another type than parameter %u of the successor", p->index);
    if (x->is_addr || x->own == p->own) return x->own != IR_UNOWNED || VF_BAD(v, "an unowned value cannot be passed on");
    return x->own == IR_NONE || VF_BAD(v, "an argument has another ownership than parameter %u of the successor", p->index);
}

bool vf_edges(Vf *v, const IrInst *i) {
    uint32_t wanted, next = ir_own_operands(i);
    if (wanted_successors(i, &wanted) && i->at.succ_count && i->at.succ_count != wanted)
        return VF_BAD(v, "%u successors instead of %u", i->at.succ_count, wanted);
    for (uint32_t s = 0; s < i->at.succ_count; s++) {
        const IrSucc *e = &i->at.succs[s];
        if (e->first != next) return VF_BAD(v, "the arguments of the successors do not follow each other");
        next += e->count;
        if (e->block->params.count < e->count) return VF_BAD(v, "more arguments than successor %u has parameters", s);
        uint32_t implicit;
        if (!vf_implicit_params(v, i, s, &implicit)) return false;
        if (implicit + e->count != e->block->params.count) return VF_BAD(v, "the arguments for successor %u do not fill its parameters", s);
        if (!implicit_edge(v, i, s, implicit)) return false;
        for (uint32_t n = 0; n < e->count; n++)
            if (!forwarded_arg(v, i->operands[e->first + n], e->block->params.items[implicit + n])) return false;
    }
    return next == i->operand_count || VF_BAD(v, "an operand goes to no successor");
}

/* ---- What happens to an operand ---- */

static VfRole role_by_conv(IrConv c) {
    return c == IR_IN_OWNED || c == IR_OUT_OWNED || c == IR_OUT_AUTORELEASED ? VF_CONSUME : VF_LOOK;
}

static const IrSlotTy *direct_result(const IrSig *sig, uint32_t n) {
    uint32_t r = 0;
    while (ir_conv_is_addr(sig->results[r].conv) || n--) r++;
    return &sig->results[r];
}

static VfRole role_of_x(const IrInst *i, uint32_t n) {
    switch (i->op) {
    case IR_END_ACCESS_OP: case IR_DEALLOC_STACK_OP: case IR_DEALLOC_PACK_OP: case IR_END_APPLY_OP: case IR_ABORT_APPLY_OP:
    case IR_END_ASYNC_LET_OP:
        return VF_END;
    case IR_MARK_UNINIT_OP: case IR_CHECK_NONCOPYABLE_OP: case IR_THROW_OP: case IR_DROP_DEINIT_OP:
        return i->operands[n]->own == IR_OWNED ? VF_CONSUME : VF_LOOK;
    case IR_ASSIGN_OR_INIT_OP: return n ? VF_LOOK : VF_CONSUME;
    case IR_BUILTIN_OP: {
        const IrBuiltinInfo *b = &ir_builtins[ir_find_builtin(i->at.text)];
        return ir_letter(b->operands, n, i->operand_count) == 'o' ? VF_CONSUME : VF_LOOK;
    }
    default: return VF_LOOK;
    }
}

VfRole vf_role(Vf *v, const IrInst *i, uint32_t n, const IrSig *call) {
    if (i->op == IR_END_BORROW_OP || i->op == IR_END_ACCESS_OP || i->op == IR_DEALLOC_PACK_OP ||
        i->op == IR_AWAIT_CONTINUATION_OP) return VF_END;
    switch (ir_letter(ir_op_info[i->op].operands, n, ir_own_operands(i))) {
    case 'o': return VF_CONSUME;
    case 'f': return i->operands[n]->own == IR_OWNED ? VF_CONSUME : VF_LOOK;      /* passes on what it gets */
    case 'x': return role_of_x(i, n);
    case 'n': return n >= ir_first_capture(i) && !(i->at.flags & IR_F_ON_STACK) ? VF_CONSUME : VF_LOOK;
    case 'c':
        if (i->op == IR_YIELD_OP) return role_by_conv(v->f->sig->yields[n].conv);
        return role_by_conv(i->op == IR_RETURN_OP ? direct_result(v->f->sig, n)->conv : ir_arg_slot(call, n - 1)->conv);
    default: return VF_LOOK;
    }
}
