/*
 * cbody_lower.c: makes IR from the tree of an inline C function.
 *
 * Numbers are Builtin integers and floats of their C size, `bool` an Int8 of 0 or 1. Pointers and objects are raw
 * pointers; what keeps an object alive is the memory it was found in, or a slot that owns it until the function ends. A
 * struct, vector or array is a raw pointer to its memory; vectors are computed number by number. All memory is allocated in the entry block, which stays open until the
 * end, and freed in the one exit block.
 *
 * Swift types occur only at the border: a parameter, result or argument has the bits of its C type, and goes through
 * memory unless it is a struct around the very builtin type.
 */
#include "cbody_int.h"
#include "lw.h"
#include "one_abi.h"
#include "rq.h"
#include "sym.h"
#include "tl.h"

#include <math.h>
#include <string.h>

typedef struct Slot {
    IrValue *alloc;                      /* NULL: not needed so far */
    IrValue *raw;                        /* the same as a pointer; may be NULL as long as nobody asked */
    bool owns;                           /* an Optional<AnyObject>, or a parameter of a type with ownership */
} Slot;

typedef struct Label { IrBlock *block; bool used; } Label;

typedef struct Target {                  /* what break and continue mean */
    Label *brk, *cont;
    const struct Target *up;
} Target;

typedef struct Switch {
    const CbNode **cases;                /* in the order of the text */
    Label *labels;
    uint32_t count, next;
} Switch;

typedef struct Low {
    OneCx *cx;
    IrModule *m;
    IrB b;
    const CbBody *body;
    IrBlock *entry;
    ONE_VEC(IrValue *) allocs;           /* in order; freed the other way round */
    ONE_VEC(IrValue *) owners;           /* addresses to destroy before that */
    Slot *params, *locals;
    IrValue *scratch, *scratch_raw;      /* eight bytes, used between two neighbouring instructions only */
    Slot result;
    Label exit;
    const Target *target;
    Switch *cases;
    uint32_t depth;                      /* of nested expressions: a sum of n numbers is n deep */
    const Ty *ints[4], *word, *bit, *pointer, *object;     /* object: Optional<AnyObject> */
    bool failed;
} Low;

typedef struct Place {
    IrValue *addr;                       /* typed as the value is; or NULL and then: */
    IrValue *raw;
    const CbField *bits;                 /* of a bit-field */
} Place;

static void *no(Low *l, OneWhy why, const char *text) {
    if (!l->failed) one_refuse(l->cx, ONE_LOWER, why, ONE_CAP_INLINE_C, l->body->func->loc, "inline C function: %s", text);
    l->failed = true;
    return NULL;
}
#define NO(l, text) no((l), ONE_WHY_UNSUPPORTED, (text))
#define UNKNOWN(l, text) no((l), ONE_WHY_UNKNOWN, (text))

/* ---- Small instructions. All of them pass on a NULL, so that only the end has to look. ---- */

static const Ty *int_ty(Low *l, uint64_t size) {
    return size == 16 ? ty_builtin(l->cx, "Int128") : l->ints[size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3];
}

static const Ty *scalar_ty(Low *l, const CbType *t) {
    if (cb_is_address(t)) return l->pointer;
    if (t->kind == CB_T_FLOAT) return ty_builtin(l->cx, t->size == 2 ? "FPIEEE16" : t->size == 4 ? "FPIEEE32" : "FPIEEE64");
    return int_ty(l, t->size);
}

/* Its value is the address of memory, and yet it can be a parameter and a result. */
static bool is_memory(const CbType *t) { return t->kind == CB_T_RECORD || t->kind == CB_T_VECTOR; }

static const char *ty_name(const Ty *builtin) { return builtin->as.builtin.ptr; }

static IrValue *builtin(Low *l, const char *name, const Ty *result, IrValue *a, IrValue *b, IrValue *c) {
    IrValue *args[3] = {a, b, c};
    return a ? irb_builtin(&l->b, name, NULL, result, args, 1u + (b != NULL) + (c != NULL)) : NULL;
}

/* `add` + the type of the operands. */
static IrValue *op1(Low *l, const char *stem, IrValue *a) {
    return a ? builtin(l, one_printf(l->cx->arena, "%s_%s", stem, ty_name(a->ty)), a->ty, a, NULL, NULL) : NULL;
}
static IrValue *op2(Low *l, const char *stem, IrValue *a, IrValue *b) {
    return a && b ? builtin(l, one_printf(l->cx->arena, "%s_%s", stem, ty_name(a->ty)), a->ty, a, b, NULL) : NULL;
}
static IrValue *compare(Low *l, const char *stem, IrValue *a, IrValue *b) {
    return a && b ? builtin(l, one_printf(l->cx->arena, "%s_%s", stem, ty_name(a->ty)), l->bit, a, b, NULL) : NULL;
}
static IrValue *to(Low *l, const char *stem, IrValue *a, const Ty *type) {
    if (!a || a->ty == type) return a;
    return builtin(l, one_printf(l->cx->arena, "%s_%s_%s", stem, ty_name(a->ty), ty_name(type)), type, a, NULL, NULL);
}

/* A number of `size` bytes as the literal its type wants: signed. */
static IrValue *int_value(Low *l, uint64_t size, uint64_t v) {
    if (size == 16) return to(l, "zext", irb_int(&l->b, l->ints[3], (int64_t)v), int_ty(l, 16));
    uint32_t unused = 64 - (uint32_t)size * 8;
    return irb_int(&l->b, int_ty(l, size), (int64_t)(v << unused) >> unused);
}
static IrValue *word_value(Low *l, uint64_t v) { return irb_int(&l->b, l->word, (int64_t)v); }
static IrValue *as_word(Low *l, IrValue *pointer) {
    return pointer ? builtin(l, "ptrtoint_Word", l->word, pointer, NULL, NULL) : NULL;
}
static IrValue *as_pointer(Low *l, IrValue *word) {
    return word ? builtin(l, "inttoptr_Word", l->pointer, word, NULL, NULL) : NULL;
}

static IrValue *offset_by(Low *l, IrValue *raw, IrValue *bytes) {
    IrValue *const both[2] = {raw, bytes};
    return raw && bytes ? irb_inst(&l->b, IR_INDEX_RAW_POINTER_OP, both, 2, NULL, NULL, 0)->results[0] : NULL;
}
static IrValue *offset(Low *l, IrValue *raw, uint64_t bytes) {
    return bytes && raw ? offset_by(l, raw, word_value(l, bytes)) : raw;
}

static IrValue *addr_of(Low *l, IrValue *raw, const Ty *ty) {
    return raw ? irb_cast(&l->b, IR_POINTER_TO_ADDRESS_OP, raw, ty) : NULL;
}
static IrValue *raw_of(Low *l, IrValue *addr) {
    return irb_inst(&l->b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0];
}
static IrValue *load(Low *l, IrValue *raw, const Ty *trivial) {
    return raw ? irb_load(&l->b, addr_of(l, raw, trivial), IR_F_TRIVIAL) : NULL;
}
static void store(Low *l, IrValue *v, IrValue *raw) {
    if (v && raw) irb_store(&l->b, v, addr_of(l, raw, v->ty), IR_F_INIT);
}

/* ---- Blocks ---- */

static void jump(Low *l, Label *to_label) {
    if (!l->b.block) return;
    if (!to_label->block) to_label->block = irb_block(&l->b);
    to_label->used = true;
    irb_br(&l->b, to_label->block, NULL, 0);
}
/* Code goes on at the label, coming from here too. If nobody jumped there, there is no such code. */
static void place(Low *l, Label *label) {
    jump(l, label);
    irb_at(&l->b, label->used ? label->block : NULL);
}

/* ---- Memory ---- */

/* As many bytes as wanted, with an alignment of up to 16: numbers and tuples of them, the large ones first. */
static const Ty *bytes_ty(Low *l, uint64_t size, uint32_t align) {
    TyElem parts[64];
    uint32_t count = 0;
    const Ty *t = align == 16 ? ty_builtin(l->cx, "Int128") : int_ty(l, align);
    const Ty *powers[64];
    uint32_t top = 0;
    uint64_t units = (size + align - 1) / align;       /* a typedef can give a struct more alignment than its size */
    for (uint32_t i = 0; units >> i; i++) {
        powers[i] = t;
        top = i + 1;
        const TyElem twice[2] = {{.type = t}, {.type = t}};
        if (units >> i > 1) t = ty_tuple(l->cx, twice, 2);
    }
    for (uint32_t i = top; i-- > 0;)
        if (units >> i & 1) parts[count++] = (TyElem){.type = powers[i]};
    return count == 1 ? parts[0].type : ty_tuple(l->cx, parts, count);
}

/* In the entry block, whatever block is being filled. */
static IrValue *allocate(Low *l, const Ty *ty, const Dcl *var) {
    IrBlock *here = l->b.block;
    irb_at(&l->b, l->entry);
    IrValue *a = irb_alloc_stack(&l->b, ty, var);
    irb_at(&l->b, here);
    *ONE_PUSH(l->cx->scratch, &l->allocs) = a;
    return a;
}

static IrValue *slot_raw(Low *l, Slot *s) {
    if (s->raw || !s->alloc) return s->raw;
    IrBlock *here = l->b.block;
    irb_at(&l->b, l->entry);
    s->raw = raw_of(l, s->alloc);
    irb_at(&l->b, here);
    return s->raw;
}

/* Memory for one object, nil at first, released when the function ends. */
static void make_owner(Low *l, Slot *s) {
    s->alloc = allocate(l, l->object, NULL);
    s->owns = true;
    *ONE_PUSH(l->cx->scratch, &l->owners) = s->alloc;
    IrValue *raw = slot_raw(l, s);
    IrBlock *here = l->b.block;
    irb_at(&l->b, l->entry);
    store(l, as_pointer(l, word_value(l, 0)), raw);
    irb_at(&l->b, here);
}

static Slot *local_slot(Low *l, uint32_t index) {
    Slot *s = &l->locals[index];
    const CbType *t = l->body->locals[index];
    if (s->alloc) return s;
    if (t->kind == CB_T_OBJECT) make_owner(l, s);
    else if (cb_is_scalar(t) && t->align > t->size) return NO(l, "a number with an alignment of its own");
    else if (cb_is_scalar(t)) s->alloc = allocate(l, scalar_ty(l, t), NULL);
    else if (cb_holds_object(t)) return NO(l, "a struct that holds objects");
    else if (t->align > 16) return NO(l, "a variable with an alignment above sixteen");
    else if (t->size) s->alloc = allocate(l, bytes_ty(l, t->size, t->align), NULL);
    else s->alloc = allocate(l, int_ty(l, 1), NULL);
    return s;
}

static IrValue *scratch(Low *l) {
    if (!l->scratch) {
        Slot s = {.alloc = allocate(l, ty_builtin(l->cx, "Int128"), NULL)};
        l->scratch = s.alloc;
        l->scratch_raw = slot_raw(l, &s);
    }
    return l->scratch_raw;
}

/* Everything is loaded before anything is stored: the two may overlap. */
static void copy_memory(Low *l, IrValue *from, IrValue *into, uint64_t size) {
    if (!from || !into || from == into || !size) return;
    if (size > 64) {
        IrValue *args[] = {into, from, int_value(l, 8, size), irb_int(&l->b, l->bit, 0)};
        irb_builtin(&l->b, "int_memmove_RawPointer_RawPointer_Int64", NULL, NULL, args, 4);
        return;
    }
    IrValue *v[11];                                    /* 64 bytes: at most 8; else 7 of eight and one of 4, 2, 1 */
    uint32_t n = 0;
    for (uint64_t at = 0, left; (left = size - at) > 0; n++) {
        uint64_t piece = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        v[n] = load(l, offset(l, from, at), int_ty(l, piece));
        at += piece;
    }
    n = 0;
    for (uint64_t at = 0, left; (left = size - at) > 0; n++) {
        uint64_t piece = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        store(l, v[n], offset(l, into, at));
        at += piece;
    }
}

/* A large piece is its own beginning, copied again and again, each time twice as much. */
static bool zero_memory(Low *l, IrValue *raw, uint64_t size) {
    uint64_t stored = size > 256 ? 64 : size;
    for (uint64_t at = 0, left; (left = stored - at) > 0;) {
        uint64_t piece = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        store(l, int_value(l, piece, 0), offset(l, raw, at));
        at += piece;
    }
    for (uint64_t done = stored; done < size && raw; done *= 2) {
        uint64_t more = size - done < done ? size - done : done;
        IrValue *args[] = {offset(l, raw, done), raw, int_value(l, 8, more), irb_int(&l->b, l->bit, 0)};
        irb_builtin(&l->b, "int_memcpy_RawPointer_RawPointer_Int64", NULL, NULL, args, 4);
    }
    return !l->failed;
}

/* ---- Objects ---- */

/* A second reference to the object, as a value that owns it. */
static IrValue *retained(Low *l, IrValue *object, const Ty *ty) {
    if (!object) return NULL;
    store(l, object, scratch(l));
    return irb_load(&l->b, addr_of(l, scratch(l), ty), IR_F_COPY);
}
/* The bits of an owned value; its reference is now somebody else's business. */
static IrValue *forgotten(Low *l, IrValue *owned) {
    if (!owned) return NULL;
    irb_store(&l->b, owned, addr_of(l, scratch(l), owned->ty), IR_F_INIT);
    return load(l, scratch(l), l->pointer);
}
/* The slot takes over the reference that `raw` stands for. The old one goes last: it may be all that keeps the new one. */
static void take_over(Low *l, Slot *s, IrValue *raw) {
    if (!raw || !s) return;
    IrValue *old = irb_load(&l->b, s->alloc, IR_F_TAKE);
    store(l, raw, slot_raw(l, s));
    irb_destroy(&l->b, old);
}

/* ---- The border to Swift ---- */

static bool same_size(Low *l, const Ty *ty, const CbType *t) {
    const TlInfo *info = tl_info(l->cx, ty, NULL);
    return (info && info->is.known && info->fixed && info->size == t->size) ||
           UNKNOWN(l, "a type that Swift does not know, or with another size") != NULL;
}
static bool is_trivial(Low *l, const Ty *ty) {
    TlClass c = tl_class(l->cx, ty, NULL);
    return c.known && c.trivial;
}

/* The number of structs around the builtin type that `v` has; -1: it is something else. */
static int layers(Low *l, const Ty *ty, const Ty *inner) {
    for (int n = 0; n < 8; n++) {
        if (ty == inner || (ty == l->bit && inner == l->ints[0])) return n;
        const Ty *const *parts;
        uint32_t count;
        if (ty_is(ty, TY_TUPLE) || !tl_parts(l->cx, ty, NULL, &parts, &count) || count != 1) return -1;
        ty = parts[0];
    }
    return -1;
}
static IrValue *wrap(Low *l, IrValue *v, const Ty *ty) {
    if (ty == v->ty) return v;
    if (ty == l->bit) return to(l, "trunc", v, l->bit);
    const Ty *const *parts;
    uint32_t count;
    if (!tl_parts(l->cx, ty, NULL, &parts, &count) || count != 1) return NULL;
    IrValue *inner = wrap(l, v, parts[0]);
    return inner ? irb_struct(&l->b, ty, &inner, 1) : NULL;
}
static IrValue *unwrap(Low *l, IrValue *v, const Ty *inner, int depth) {
    for (; depth > 0; depth--) {
        uint32_t count;
        v = irb_destructure(&l->b, v, &count)[0];
    }
    return v->ty == l->bit && inner != l->bit ? to(l, "zext", v, inner) : v;
}

/* A C scalar as a trivial value of that Swift type, and back. */
static IrValue *to_swift(Low *l, IrValue *v, const Ty *ty) {
    if (!v) return NULL;
    if (layers(l, ty, v->ty) >= 0) return wrap(l, v, ty);
    store(l, v, scratch(l));
    return load(l, scratch(l), ty);
}
static IrValue *from_swift(Low *l, IrValue *v, const Ty *inner) {
    int depth = layers(l, v->ty, inner);
    if (depth >= 0) return unwrap(l, v, inner, depth);
    store(l, v, scratch(l));
    return load(l, scratch(l), inner);
}

static bool enter_param(Low *l, uint32_t i, IrValue *v, IrConv conv) {
    const CbType *t = l->body->type->params[i];
    Slot *s = &l->params[i];
    if (!same_size(l, v->ty, t)) return false;
    if (ir_conv_is_addr(conv)) return UNKNOWN(l, "a parameter that is passed as an address") != NULL;
    if (cb_holds_object(t) && t->kind != CB_T_OBJECT) return NO(l, "a struct that holds objects") != NULL;
    if (is_trivial(l, v->ty)) {
        if (t->kind == CB_T_OBJECT) return UNKNOWN(l, "an object that Swift does not count") != NULL;
        if (cb_is_scalar(t)) {
            s->alloc = allocate(l, scalar_ty(l, t), NULL);
            irb_store(&l->b, from_swift(l, v, s->alloc->ty), s->alloc, IR_F_INIT);
        } else {
            s->alloc = allocate(l, v->ty, NULL);
            irb_store(&l->b, v, s->alloc, IR_F_INIT);
        }
        return true;
    }
    if (!cb_is_address(t)) return UNKNOWN(l, "a struct that Swift counts references in") != NULL;
    IrValue *owned = v->own == IR_OWNED ? v : irb_copy(&l->b, v);
    if (t->kind == CB_T_OBJECT) {
        make_owner(l, s);
        irb_store(&l->b, owned, addr_of(l, slot_raw(l, s), v->ty), IR_F_INIT);
        return true;
    }
    /* A pointer to C, an object to Swift. The variable may change; what was passed lives as long as the function. */
    if (v->own == IR_OWNED) return NO(l, "a parameter that the function has to release") != NULL;
    IrValue *owner = allocate(l, v->ty, NULL);
    irb_store(&l->b, owned, owner, IR_F_INIT);
    *ONE_PUSH(l->cx->scratch, &l->owners) = owner;
    s->alloc = allocate(l, l->pointer, NULL);
    irb_store(&l->b, load(l, raw_of(l, owner), l->pointer), s->alloc, IR_F_INIT);
    return true;
}

static bool is_noreturn_void(const Low *l) {
    const IrSig *sig = l->b.f->sig;
    return l->body->type->of->kind == CB_T_VOID && sig->result_count == 1 &&
           ty_is_never(l->cx, sig->results[0].ty);
}

static bool enter(Low *l) {
    const IrSig *sig = l->b.f->sig;
    const CbType *t = l->body->type;
    bool plain = sig->rep == IR_REP_C && !sig->async && !sig->error && !sig->generics && !sig->yield_count;
    bool noreturn_void = plain && is_noreturn_void(l);
    if (!plain || sig->param_count != t->param_count || ir_sig_first_param(sig) != 0 ||
        (!noreturn_void && sig->result_count != (t->of->kind == CB_T_VOID ? 0u : 1u)))
        return UNKNOWN(l, "a signature that does not fit") != NULL;
    for (uint32_t i = 0; i < t->param_count; i++)
        if (!enter_param(l, i, l->entry->params.items[i], sig->params[i].conv)) return false;
    if (!sig->result_count || noreturn_void) return true;
    if (!same_size(l, sig->results[0].ty, t->of)) return false;
    if (is_memory(t->of)) l->result.alloc = allocate(l, sig->results[0].ty, NULL);
    else l->result.alloc = allocate(l, scalar_ty(l, t->of), NULL);
    return true;
}

/* The value to return, before anything is released. */
static IrValue *result_value(Low *l) {
    const IrSlotTy *r = &l->b.f->sig->results[0];
    const CbType *t = l->body->type->of;
    if (is_trivial(l, r->ty)) {
        if (t->kind == CB_T_OBJECT) return UNKNOWN(l, "an object that Swift does not count");
        if (is_memory(t)) return irb_load(&l->b, l->result.alloc, IR_F_TRIVIAL);
        return to_swift(l, irb_load(&l->b, l->result.alloc, IR_F_TRIVIAL), r->ty);
    }
    if (!cb_is_address(t) || (r->conv != IR_OUT_OWNED && r->conv != IR_OUT_AUTORELEASED))
        return UNKNOWN(l, "a result whose ownership is not known");
    bool gives_away = t->kind == CB_T_POINTER && r->conv == IR_OUT_OWNED;       /* C counts for itself */
    return irb_load(&l->b, addr_of(l, slot_raw(l, &l->result), r->ty), gives_away ? IR_F_TAKE : IR_F_COPY);
}

static void leave(Low *l) {
    place(l, &l->exit);
    if (!l->b.block) return;
    if (is_noreturn_void(l)) {
        irb_builtin(&l->b, "int_trap", NULL, NULL, NULL, 0);
        irb_unreachable(&l->b);
        return;
    }
    IrValue *v = l->result.alloc ? result_value(l) : NULL;
    if (l->failed) return;
    for (uint32_t i = l->owners.count; i-- > 0;) irb_destroy_addr(&l->b, l->owners.items[i]);
    for (uint32_t i = l->allocs.count; i-- > 0;) irb_dealloc_stack(&l->b, l->allocs.items[i]);
    irb_return(&l->b, v);
}

/* ---- Places ---- */

static IrValue *value(Low *l, const CbNode *n);
static void branch(Low *l, const CbNode *n, Label *yes, Label *no_);
static bool statement(Low *l, const CbNode *n);
static bool lanes(Low *l, const CbNode *n, IrValue **out);

static IrValue *place_raw(Low *l, Place p) { return p.raw || !p.addr ? p.raw : raw_of(l, p.addr); }

static Place slot_place(Low *l, Slot *s, const CbType *t) {
    if (!s) return (Place){0};
    if (cb_is_scalar(t) && !s->owns) return (Place){.addr = s->alloc};
    return (Place){.raw = slot_raw(l, s)};
}

static IrFunc *function(Low *l, const CbNode *n) {
    const Dcl *d = dcl_c_decl(l->cx, l->body->func, n->text);
    if (!d) return UNKNOWN(l, "a function that was not imported");
    const TlFuncRef ref = {.decl = d, .entry = TL_ENTRY_SELF, .foreign = true};
    const IrSig *sig = tl_sig_of(l->cx, ref);
    if (!sig) return UNKNOWN(l, "a function whose signature is not known");
    SymLink link = {.linkage = IR_SHARED};
    const char *symbol;
    if (dcl_reach(l->cx, d) == DCL_INLINE_C) {
        symbol = rq_inline_c(l->cx, d, l->b.loc);
    } else {
        symbol = sym_foreign(l->cx, d);
        if (!sym_link(l->cx, ref, &link)) symbol = NULL;
    }
    if (!symbol) return UNKNOWN(l, "a function whose symbol is not known");
    return ir_func(l->m, symbol, link.linkage, sig, d);
}

static IrValue *global(Low *l, const CbNode *n) {
    const bool is_tls = (n->op & 2) != 0;
    const Dcl *d = dcl_c_decl(l->cx, l->body->func, n->text);
    const Ty *ty = d ? dcl_type(l->cx, d) : NULL;
    if (is_tls && !d) {
        if (!cb_is_scalar(n->type) || n->type->kind == CB_T_OBJECT)
            return NO(l, "a thread-local variable");
        ty = scalar_ty(l, n->type);
        if (!ty) return UNKNOWN(l, "a variable that was not imported");
        const char *symbol = one_printf(l->cx->arena, "%.*s", (int)n->text.len, n->text.ptr);
        /* Mark the external C TLS symbol so the object gate accepts it as declared externally. */
        AstAttr *attr = ONE_NEW(l->cx->arena, AstAttr);
        attr->name = sv_from_cstr("_extern");
        AstDecl *ast = ONE_NEW(l->cx->arena, AstDecl);
        ast->kind = DECL_FUNC;
        ast->attrs = (AstAttrList){.items = attr, .count = 1};
        Dcl *ext = ONE_NEW(l->cx->arena, Dcl);
        ext->kind = DCL_VAR;
        ext->access = DCL_PRIVATE;
        ext->name = sv_from_cstr(symbol);
        ext->ast = ast;
        ext->file = UINT32_MAX;
        IrGlobal *g = ir_global(l->m, symbol, IR_EXTERNAL, ty, ext);
        if (!g) return NULL;
        g->is_tls = true;
        return raw_of(l, irb_global_addr(&l->b, g, false));
    }
    if (n->type->kind == CB_T_RECORD && n->type->incomplete) {
        if (!d) return UNKNOWN(l, "a variable that was not imported");
        ty = l->ints[0];
    } else {
        if (!ty || !ty_known(ty) || !(ty = tl_lower(l->cx, ty, tl_exact()))) return UNKNOWN(l, "a variable that was not imported");
        if (!same_size(l, ty, n->type)) return NULL;
    }
    if (n->type->kind == CB_T_OBJECT && !(n->op & 1)) return NO(l, "a variable with an object that can change");
    SymLink link;
    const char *symbol = sym_foreign(l->cx, d);
    if (!symbol || !sym_link_data(l->cx, d, NULL, &link)) return UNKNOWN(l, "a variable whose symbol is not known");
    IrGlobal *g = ir_global(l->m, symbol, link.linkage, ty, d);
    if (g && is_tls) g->is_tls = true;
    return g ? raw_of(l, irb_global_addr(&l->b, g, false)) : NULL;
}

static Place place_of(Low *l, const CbNode *n) {
    switch (n->kind) {
    case CB_PARAM: return slot_place(l, &l->params[n->index], n->type);
    case CB_LOCAL: return slot_place(l, local_slot(l, n->index), n->type);
    case CB_GLOBAL: return (Place){.raw = global(l, n)};
    case CB_DEREF: return (Place){.raw = value(l, n->kids[0])};
    case CB_MEMBER: {
        const CbField *f = &n->kids[0]->type->fields[n->index];
        IrValue *record = n->kids[0]->type->kind == CB_T_RECORD ? value(l, n->kids[0]) : NULL;
        return (Place){.raw = offset(l, record, f->offset), .bits = f->bits ? f : NULL};
    }
    case CB_LANE: return (Place){.raw = offset(l, value(l, n->kids[0]), n->index * n->type->size)};
    case CB_INDEX: {
        IrValue *base = value(l, n->kids[0]);
        const CbNode *i = n->kids[1];
        uint64_t size = n->type->size;
        if (i->kind == CB_INT) return (Place){.raw = offset(l, base, i->number * size)};
        IrValue *at = to(l, "truncOrBitCast", value(l, i), l->word);
        if (size != 1) at = op2(l, "mul", at, word_value(l, size));
        return (Place){.raw = offset_by(l, base, at)};
    }
    default: return (Place){.raw = value(l, n)};       /* a struct that is no variable lies in memory as well */
    }
}

/* Objects can be read where something is sure to keep them: a variable of ours, or a constant. */
static bool may_read_object(const CbNode *n) { return n->kind == CB_PARAM || n->kind == CB_LOCAL || n->kind == CB_GLOBAL; }

static IrValue *load_bits(Low *l, IrValue *raw, const CbField *f) {
    uint64_t size = f->type->size;
    uint32_t width = size == 8 ? 64 : 32;
    IrValue *v = to(l, "zext", load(l, raw, int_ty(l, size)), int_ty(l, width / 8));
    v = op2(l, "shl", v, int_value(l, width / 8, width - f->shift - f->bits));
    v = op2(l, f->type->is_signed ? "ashr" : "lshr", v, int_value(l, width / 8, width - f->bits));
    return size < 4 ? to(l, "trunc", v, int_ty(l, size)) : v;
}

static void store_bits(Low *l, IrValue *v, IrValue *raw, const CbField *f) {
    const Ty *unit = int_ty(l, f->type->size), *wide = int_ty(l, f->type->size == 8 ? 8 : 4);
    uint64_t size = f->type->size == 8 ? 8 : 4, ones = f->bits == 64 ? UINT64_MAX : (UINT64_C(1) << f->bits) - 1;
    IrValue *old = to(l, "zext", load(l, raw, unit), wide);
    old = op2(l, "and", old, int_value(l, size, ~(ones << f->shift)));
    v = op2(l, "and", to(l, "zext", v, wide), int_value(l, size, ones));
    v = op2(l, "or", old, op2(l, "shl", v, int_value(l, size, f->shift)));
    store(l, to(l, "trunc", v, unit), raw);
}

static IrValue *load_place(Low *l, Place p, const CbType *t) {
    if (!cb_is_scalar(t)) return place_raw(l, p);
    if (p.bits) return load_bits(l, p.raw, p.bits);
    if (p.addr) return irb_load(&l->b, p.addr, IR_F_TRIVIAL);
    return load(l, p.raw, scalar_ty(l, t));
}

static void store_place(Low *l, IrValue *v, Place p, const CbType *t) {
    if (!v || (!p.addr && !p.raw)) return;
    if (!cb_is_scalar(t)) copy_memory(l, v, place_raw(l, p), t->size);
    else if (p.bits) store_bits(l, v, p.raw, p.bits);
    else if (p.addr) irb_store(&l->b, v, p.addr, IR_F_INIT);
    else store(l, v, p.raw);
}

/* ---- Numbers ---- */

static bool is_zero(const CbNode *n) { return n->kind == CB_INT && n->number == 0; }

static uint16_t double_to_f16_bits(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    uint16_t sign = (uint16_t)((u >> 48) & 0x8000u);
    uint32_t exp = (uint32_t)((u >> 52) & 0x7ffu);
    uint64_t frac = u & ((UINT64_C(1) << 52) - 1u);
    if (exp == 0x7ffu)
        return (uint16_t)(sign | (frac ? 0x7e00u | (uint16_t)(frac >> 42) : 0x7c00u));
    if (exp == 0u) return sign;
    int e = (int)exp - 1023;
    if (e > 15) return (uint16_t)(sign | 0x7c00u);
    if (e >= -14) {
        uint32_t half_exp = (uint32_t)(e + 15);
        uint32_t mant = (uint32_t)(frac >> 42);
        uint64_t rem = frac & ((UINT64_C(1) << 42) - 1u);
        uint64_t half = UINT64_C(1) << 41;
        if (rem > half || (rem == half && (mant & 1u))) {
            if (++mant == 0x400u) {
                mant = 0u;
                if (++half_exp >= 31u) return (uint16_t)(sign | 0x7c00u);
            }
        }
        return (uint16_t)(sign | (half_exp << 10) | mant);
    }
    if (e >= -25) {
        uint32_t shift = (uint32_t)(28 - e);
        uint64_t sig = (UINT64_C(1) << 52) | frac;
        uint32_t mant = (uint32_t)(sig >> shift);
        uint64_t rem = sig & ((UINT64_C(1) << shift) - 1u);
        uint64_t half = UINT64_C(1) << (shift - 1u);
        if (rem > half || (rem == half && (mant & 1u))) mant++;
        return (uint16_t)(sign | mant);
    }
    return sign;
}

static IrValue *float_value(Low *l, const CbNode *n) {
    uint64_t bits = n->number;
    if (n->type->size == 2) {
        double d;
        memcpy(&d, &bits, sizeof d);
        bits = double_to_f16_bits(d);
    } else if (n->type->size == 4) {
        double d;
        uint32_t small;
        memcpy(&d, &bits, sizeof d);
        float f = (float)d;
        memcpy(&small, &f, sizeof small);
        bits = small;
    }
    return irb_float(&l->b, scalar_ty(l, n->type), bits);
}

static IrValue *resized(Low *l, IrValue *v, const CbType *from, uint64_t size) {
    if (from->size == size) return v;
    return to(l, from->size > size ? "trunc" : from->is_signed ? "sext" : "zext", v, int_ty(l, size));
}

/* Small integers become floats, and floats small integers, by way of 32 bits. */
static IrValue *convert_number(Low *l, IrValue *v, const CbType *from, const CbType *type) {
    const Ty *target = scalar_ty(l, type);
    if (from->kind == CB_T_FLOAT && type->kind == CB_T_FLOAT)
        return to(l, type->size > from->size ? "fpext" : "fptrunc", v, target);
    if (from->kind == CB_T_FLOAT) {
        if (type->size >= 4) return to(l, type->is_signed ? "fptosi" : "fptoui", v, target);
        return to(l, "trunc", to(l, "fptosi", v, l->ints[2]), target);
    }
    if (type->kind != CB_T_FLOAT) return resized(l, v, from, type->size);
    bool small = from->size < 4;
    return to(l, from->is_signed || small ? "sitofp" : "uitofp", small ? resized(l, v, from, 4) : v, target);
}

static bool is_logical(const CbNode *n);
static IrValue *truth(Low *l, const CbNode *n);
static IrValue *logical(Low *l, const CbNode *n);

static IrValue *cast(Low *l, const CbNode *n) {
    const CbNode *kid = n->kids[0];
    const CbType *type = n->type, *from = kid->type;
    if (type->kind == CB_T_BOOL && from->kind != CB_T_BOOL) {
        if (is_logical(kid)) return to(l, "trunc", logical(l, kid), l->ints[0]);
        return to(l, "zext", truth(l, kid), l->ints[0]);
    }
    IrValue *v = value(l, kid);
    if (type->kind == CB_T_VOID || !v) return NULL;
    if (n->op == CB_BRIDGE_RETAINED) return forgotten(l, retained(l, v, l->object));
    if (n->op == CB_BRIDGE_TRANSFER) { take_over(l, local_slot(l, n->index), v); return v; }
    if (cb_is_address(type)) {
        if (cb_is_address(from)) return v;
        return as_pointer(l, to(l, "truncOrBitCast", resized(l, v, from, 8), l->word));
    }
    if (cb_is_address(from)) {
        v = to(l, "sextOrBitCast", as_word(l, v), l->ints[3]);
        return type->size < 8 ? to(l, "trunc", v, int_ty(l, type->size)) : v;
    }
    return cb_is_number(type) ? convert_number(l, v, from, type) : v;
}

/* C lets the compiler make one operation of `a * b + c`, and the stock compiler does so whenever a product is written
 * right there as an operand, also behind a minus. The left one goes first. */
static bool is_real(const CbType *t) { return t->kind == CB_T_FLOAT || (t->kind == CB_T_VECTOR && t->of->kind == CB_T_FLOAT); }
static const CbNode *product(const CbNode *n, bool *negative) {
    *negative = n->kind == CB_UNARY && n->op == CB_OP_NEG;
    if (*negative) n = n->kids[0];
    return n->kind == CB_BINARY && n->op == CB_OP_MUL && is_real(n->type) ? n : NULL;
}
static bool hides_product(const CbNode *n) {           /* `(x, a * b)`: refused rather than rounded twice */
    bool ignored;
    while (n->kind == CB_BINARY && n->op == CB_OP_COMMA) n = n->kids[1];
    return product(n, &ignored) != NULL;
}

static IrValue *fused(Low *l, IrValue *a, IrValue *b, bool minus_product, IrValue *sum, bool minus_sum) {
    if (minus_product) a = op1(l, "fneg", a);
    if (minus_sum) sum = op1(l, "fneg", sum);
    if (!a || !b || !sum) return NULL;
    return builtin(l, one_printf(l->cx->arena, "int_fma_%s", ty_name(a->ty)), a->ty, a, b, sum);
}

static IrValue *float_sum(Low *l, bool minus, const CbNode *left, const CbNode *right) {
    bool negative;
    if (l->body->apart) {
        IrValue *a = value(l, left);
        return op2(l, minus ? "fsub" : "fadd", a, value(l, right));
    }
    const CbNode *mul = product(left, &negative);
    if (mul) {
        IrValue *a = value(l, mul->kids[0]), *b = value(l, mul->kids[1]);
        return fused(l, a, b, negative, value(l, right), minus);
    }
    mul = product(right, &negative);
    if (hides_product(left) || (!mul && hides_product(right))) return NO(l, "a product behind a comma");
    IrValue *sum = value(l, left);
    if (!mul) return op2(l, minus ? "fsub" : "fadd", sum, value(l, right));
    IrValue *a = value(l, mul->kids[0]), *b = value(l, mul->kids[1]);
    return fused(l, a, b, minus != negative, sum, false);
}

static IrValue *arithmetic(Low *l, CbOp op, const CbType *t, IrValue *a, IrValue *b) {
    bool f = t->kind == CB_T_FLOAT, s = t->is_signed;
    switch (op) {
    case CB_OP_ADD: return op2(l, f ? "fadd" : "add", a, b);
    case CB_OP_SUB: return op2(l, f ? "fsub" : "sub", a, b);
    case CB_OP_MUL: return op2(l, f ? "fmul" : "mul", a, b);
    case CB_OP_DIV: return op2(l, f ? "fdiv" : s ? "sdiv" : "udiv", a, b);
    case CB_OP_REM: return op2(l, s ? "srem" : "urem", a, b);
    case CB_OP_AND: return op2(l, "and", a, b);
    case CB_OP_OR: return op2(l, "or", a, b);
    case CB_OP_XOR: return op2(l, "xor", a, b);
    case CB_OP_SHL: return op2(l, "shl", a, b);
    case CB_OP_SHR: return op2(l, s ? "ashr" : "lshr", a, b);
    default: return NO(l, "an operator that is not translated");
    }
}

static IrValue *moved_pointer(Low *l, bool minus, IrValue *pointer, const CbNode *count, uint64_t size) {
    if (count->kind == CB_INT) return offset(l, pointer, (minus ? 0 - count->number : count->number) * size);
    IrValue *n = to(l, "truncOrBitCast", value(l, count), l->word);
    if (size != 1) n = op2(l, "mul", n, word_value(l, size));
    if (minus) n = op2(l, "sub", word_value(l, 0), n);
    return offset_by(l, pointer, n);
}

static IrValue *compared(Low *l, int op, const CbType *t, IrValue *a, IrValue *b) {
    static const char *const names[3][6] = {
        {"cmp_eq", "cmp_ne", "cmp_ult", "cmp_ule", "cmp_ugt", "cmp_uge"},
        {"cmp_eq", "cmp_ne", "cmp_slt", "cmp_sle", "cmp_sgt", "cmp_sge"},
        {"fcmp_oeq", "fcmp_une", "fcmp_olt", "fcmp_ole", "fcmp_ogt", "fcmp_oge"},
    };
    return compare(l, names[t->kind == CB_T_FLOAT ? 2 : t->is_signed][op - CB_OP_EQ], a, b);
}

static IrValue *comparison(Low *l, const CbNode *n) {
    const CbType *t = n->kids[0]->type;
    IrValue *a = value(l, n->kids[0]), *b = value(l, n->kids[1]);
    if (cb_is_address(t)) { a = as_word(l, a); b = as_word(l, b); }
    return compared(l, n->op, t, a, b);
}

static bool is_comparison(const CbNode *n) { return n->kind == CB_BINARY && n->op >= CB_OP_EQ && n->op <= CB_OP_GE; }
static bool is_logical(const CbNode *n) {
    return (n->kind == CB_BINARY && (n->op == CB_OP_LAND || n->op == CB_OP_LOR)) ||
           (n->kind == CB_UNARY && n->op == CB_OP_LNOT);
}

/* One bit: whether the value is not zero. */
static IrValue *truth(Low *l, const CbNode *n) {
    if (is_comparison(n)) return comparison(l, n);
    IrValue *v = value(l, n);
    if (n->type->kind == CB_T_FLOAT) return compare(l, "fcmp_une", v, irb_float(&l->b, scalar_ty(l, n->type), 0));
    if (cb_is_address(n->type)) v = as_word(l, v);
    return v ? compare(l, "cmp_ne", v, irb_int(&l->b, v->ty, 0)) : NULL;
}

/* One level down in an expression; `depth` counts back at its end. Deeper ones would not fit on the stack. */
static bool deeper(Low *l) {
    if (l->failed || (l->depth >= 2000 && !NO(l, "an expression with thousands of parts"))) return false;
    l->depth++;
    return true;
}

static void branch_inside(Low *l, const CbNode *n, Label *yes, Label *no_) {
    if (n->kind == CB_INT) { jump(l, n->number ? yes : no_); irb_at(&l->b, NULL); return; }
    if (n->kind == CB_UNARY && n->op == CB_OP_LNOT) { branch(l, n->kids[0], no_, yes); return; }
    if (n->kind == CB_BINARY && (n->op == CB_OP_LAND || n->op == CB_OP_LOR)) {
        Label second = {0};
        if (n->op == CB_OP_LAND) branch(l, n->kids[0], &second, no_);
        else branch(l, n->kids[0], yes, &second);
        place(l, &second);
        branch(l, n->kids[1], yes, no_);
        return;
    }
    IrValue *c = truth(l, n);
    if (!c || !l->b.block) return;
    if (!yes->block) yes->block = irb_block(&l->b);
    if (!no_->block) no_->block = irb_block(&l->b);
    yes->used = no_->used = true;
    irb_cond_br(&l->b, c, yes->block, no_->block);
}

static void branch(Low *l, const CbNode *n, Label *yes, Label *no_) {
    if (!deeper(l)) return;
    branch_inside(l, n, yes, no_);
    l->depth--;
}

/* ---- Expressions ---- */

/* The end of a choice: where the ways meet, with the value each brings. */
typedef struct Join { IrBlock *block; IrValue *param; const Ty *ty; } Join;

static void bring(Low *l, Join *j, IrValue *v) {
    if (!l->b.block || (j->ty && !v)) return;
    if (!j->block) {
        j->block = irb_block(&l->b);
        if (j->ty) j->param = irb_param(&l->b, j->block, j->ty, false, IR_NONE);
    }
    irb_br(&l->b, j->block, &v, j->ty ? 1 : 0);
}
/* A value for code that nothing reaches. */
static IrValue *nothing(Low *l, const Ty *ty) {
    return irb_inst(&l->b, IR_UNDEF_OP, NULL, 0, &(IrAttrs){.ty = ty}, NULL, 0)->results[0];
}
static IrValue *meet(Low *l, const Join *j) {
    irb_at(&l->b, j->block);
    return j->param || !j->ty || l->failed ? j->param : nothing(l, j->ty);
}

static IrValue *conditional(Low *l, const CbNode *n) {
    Label yes = {0}, no_ = {0};
    bool is_void = n->type->kind == CB_T_VOID;
    Join j = {.ty = is_void ? NULL : cb_is_scalar(n->type) ? scalar_ty(l, n->type) : l->pointer};
    branch(l, n->kids[0], &yes, &no_);
    place(l, &yes);
    bring(l, &j, value(l, n->kids[1]));
    irb_at(&l->b, NULL);
    place(l, &no_);
    bring(l, &j, value(l, n->kids[2]));
    return meet(l, &j);
}

static IrValue *logical(Low *l, const CbNode *n) {
    Label yes = {0}, no_ = {0};
    Join j = {.ty = l->ints[2]};
    branch(l, n, &yes, &no_);
    place(l, &yes);
    bring(l, &j, int_value(l, 4, 1));
    irb_at(&l->b, NULL);
    place(l, &no_);
    bring(l, &j, int_value(l, 4, 0));
    return meet(l, &j);
}

/* ---- Vectors ----
 * The numbers of one, each a value of its own. Doing the same to every number gives the bits that the instruction for the
 * whole vector gives. */

/* Not in memory yet. */
static bool is_computed(const CbNode *n) {
    if (n->type->kind != CB_T_VECTOR) return false;
    if (n->kind == CB_BINARY) return n->op != CB_OP_COMMA;
    return n->kind == CB_UNARY || n->kind == CB_SPLAT || n->kind == CB_SHUFFLE || n->kind == CB_COMPOUND || n->kind == CB_BITS ||
           n->kind == CB_BUILTIN || n->kind == CB_CONVERT;
}

static IrValue **new_lanes(Low *l, const CbNode *of) { return ONE_NEW_N(l->cx->scratch, IrValue *, of->type->count); }

static bool load_lanes(Low *l, IrValue *raw, const CbType *t, IrValue **out) {
    for (uint32_t i = 0; i < t->count; i++) out[i] = load(l, offset(l, raw, i * t->of->size), scalar_ty(l, t->of));
    return !l->failed;
}
static void store_lanes(Low *l, IrValue *const *v, const CbType *t, IrValue *raw) {
    for (uint32_t i = 0; i < t->count && raw; i++) store(l, v[i], offset(l, raw, i * t->of->size));
}

/* As float_sum. */
static bool vector_sum(Low *l, bool minus, const CbNode *left, const CbNode *right, IrValue **out) {
    const uint32_t count = (uint32_t)left->type->count;
    IrValue **x = new_lanes(l, left), **y = new_lanes(l, left), **sum = new_lanes(l, left);
    bool negative = false;
    const CbNode *mul = l->body->apart ? NULL : product(left, &negative);
    if (mul) {
        if (!lanes(l, mul->kids[0], x) || !lanes(l, mul->kids[1], y) || !lanes(l, right, sum)) return false;
        for (uint32_t i = 0; i < count; i++) out[i] = fused(l, x[i], y[i], negative, sum[i], minus);
        return !l->failed;
    }
    if (!l->body->apart) mul = product(right, &negative);
    if (!l->body->apart && (hides_product(left) || (!mul && hides_product(right)))) return NO(l, "a product behind a comma") != NULL;
    if (!lanes(l, left, sum)) return false;
    if (mul) {
        if (!lanes(l, mul->kids[0], x) || !lanes(l, mul->kids[1], y)) return false;
        for (uint32_t i = 0; i < count; i++) out[i] = fused(l, x[i], y[i], minus != negative, sum[i], false);
        return !l->failed;
    }
    if (!lanes(l, right, y)) return false;
    for (uint32_t i = 0; i < count; i++) out[i] = op2(l, minus ? "fsub" : "fadd", sum[i], y[i]);
    return !l->failed;
}

static bool vector_binary(Low *l, const CbNode *n, IrValue **out) {
    const CbNode *left = n->kids[0], *right = n->kids[1];
    const CbType *of = left->type->of;
    if (of->kind == CB_T_FLOAT && (n->op == CB_OP_ADD || n->op == CB_OP_SUB)) return vector_sum(l, n->op == CB_OP_SUB, left, right, out);
    IrValue **a = new_lanes(l, left), **b = new_lanes(l, left);
    if (!lanes(l, left, a) || !lanes(l, right, b)) return false;
    for (uint32_t i = 0; i < n->type->count; i++) {
        if (!is_comparison(n)) { out[i] = arithmetic(l, n->op, of, a[i], b[i]); continue; }
        IrValue *yes = to(l, "zext", compared(l, n->op, of, a[i], b[i]), int_ty(l, of->size));
        out[i] = op2(l, "sub", int_value(l, of->size, 0), yes);
    }
    return !l->failed;
}

/* One of two integers, without a jump. */
static IrValue *chosen(Low *l, IrValue *which, IrValue *yes, IrValue *no_) {
    if (!which || !yes || !no_) return NULL;
    IrValue *ones = irb_int(&l->b, yes->ty, -1), *mask = op2(l, "sub", irb_int(&l->b, yes->ty, 0), to(l, "zext", which, yes->ty));
    return op2(l, "or", op2(l, "and", yes, mask), op2(l, "and", no_, op2(l, "xor", mask, ones)));
}

/* One of two values of any trivial type. */
static IrValue *choose_val(Low *l, IrValue *which, IrValue *yes, IrValue *no_) {
    if (!which || !yes || !no_) return NULL;
    Join j = {.ty = yes->ty};
    IrBlock *y = irb_block(&l->b), *n = irb_block(&l->b);
    irb_cond_br(&l->b, which, y, n);
    irb_at(&l->b, y);
    bring(l, &j, yes);
    irb_at(&l->b, n);
    bring(l, &j, no_);
    return meet(l, &j);
}

static IrValue *fp_const(Low *l, const Ty *ty, uint64_t size, double val) {
    uint64_t bits = 0;
    if (size == 2) bits = double_to_f16_bits(val);
    else if (size == 4) { float f = (float)val; uint32_t u; memcpy(&u, &f, 4); bits = u; }
    else memcpy(&bits, &val, 8);
    return irb_float(&l->b, ty, bits);
}

static IrValue *with_overflow(Low *l, const char *op, IrValue *a, IrValue *b, IrValue **overflow_out) {
    if (!a || !b) return NULL;
    const TyElem elems[2] = {{.type = a->ty}, {.type = l->bit}};
    const Ty *pair_ty = ty_tuple(l->cx, elems, 2);
    IrValue *args[3] = {a, b, irb_int(&l->b, l->bit, 0)};
    IrValue *pair = irb_builtin(&l->b, one_printf(l->cx->arena, "%s_with_overflow_%s", op, ty_name(a->ty)), NULL, pair_ty, args, 3);
    if (!pair) return NULL;
    uint32_t count = 0;
    IrValue *const *parts = irb_destructure(&l->b, pair, &count);
    *overflow_out = parts[1];
    return parts[0];
}

static IrValue *bitreverse_val(Low *l, IrValue *v, uint64_t size) {
    if (!v) return NULL;
    if (size == 2 || size == 4 || size == 8) v = op1(l, "int_bswap", v);
    const uint64_t m4 = UINT64_C(0x0f0f0f0f0f0f0f0f), m2 = UINT64_C(0x3333333333333333), m1 = UINT64_C(0x5555555555555555);
    const uint64_t masks[3] = {m4, m2, m1};
    const uint64_t shifts[3] = {4, 2, 1};
    for (int i = 0; i < 3; i++) {
        IrValue *lo = op2(l, "shl", op2(l, "and", v, int_value(l, size, masks[i])), int_value(l, size, shifts[i]));
        IrValue *hi = op2(l, "lshr", op2(l, "and", v, int_value(l, size, ~masks[i])), int_value(l, size, shifts[i]));
        v = op2(l, "or", lo, hi);
    }
    return v;
}

static IrValue *roundeven_val(Low *l, IrValue *v, uint64_t size) {
    if (!v) return NULL;
    const Ty *ty = v->ty;
    IrValue *ax = op1(l, "int_fabs", v);
    IrValue *limit = fp_const(l, ty, size, size == 4 ? 8388608.0 : 4503599627370496.0);
    IrValue *small = compare(l, "fcmp_olt", ax, limit);
    IrBlock *do_round = irb_block(&l->b), *keep = irb_block(&l->b);
    Join j = {.ty = ty};
    irb_cond_br(&l->b, small, do_round, keep);
    irb_at(&l->b, keep);
    bring(l, &j, v);
    irb_at(&l->b, do_round);
    IrValue *t = op1(l, "int_trunc", ax);
    IrValue *frac = op2(l, "fsub", ax, t);
    IrValue *half = fp_const(l, ty, size, 0.5), *one = fp_const(l, ty, size, 1.0), *two = fp_const(l, ty, size, 2.0);
    IrValue *gt = compare(l, "fcmp_ogt", frac, half);
    IrValue *eq = compare(l, "fcmp_oeq", frac, half);
    IrValue *even_t = op2(l, "fmul", op1(l, "int_trunc", op2(l, "fmul", t, half)), two);
    IrValue *odd = compare(l, "fcmp_une", t, even_t);
    IrValue *bump = op2(l, "or", gt, op2(l, "and", eq, odd));
    IrValue *mag = choose_val(l, bump, op2(l, "fadd", t, one), t);
    bring(l, &j, op2(l, "int_copysign", mag, v));
    return meet(l, &j);
}

static IrValue *saturating_op(Low *l, bool is_sub, const CbType *of, IrValue *a, IrValue *b) {
    IrValue *ov = NULL;
    const char *op = is_sub ? (of->is_signed ? "ssub" : "usub") : (of->is_signed ? "sadd" : "uadd");
    IrValue *res = with_overflow(l, op, a, b, &ov);
    if (!of->is_signed) return chosen(l, ov, int_value(l, of->size, is_sub ? 0 : UINT64_MAX), res);
    const uint64_t hi = UINT64_C(1) << (of->size * 8 - 1);
    IrValue *neg = compare(l, "cmp_slt", a, int_value(l, of->size, 0));
    IrValue *sat = chosen(l, neg, int_value(l, of->size, hi), int_value(l, of->size, hi - 1));
    return chosen(l, ov, sat, res);
}

static IrValue *ieee_minmax(Low *l, bool is_max, uint64_t sz, IrValue *a, IrValue *b) {
    if (!a || !b) return NULL;
    IrValue *zero = fp_const(l, a->ty, sz, 0.0);
    IrValue *uno = compare(l, "fcmp_uno", a, b);
    IrValue *both_zero = op2(l, "and", compare(l, "fcmp_oeq", a, zero), compare(l, "fcmp_oeq", b, zero));
    store(l, a, scratch(l));
    IrValue *abits = load(l, scratch(l), int_ty(l, sz));
    IrValue *a_neg = compare(l, "cmp_slt", abits, int_value(l, sz, 0));
    IrValue *z_res = choose_val(l, a_neg, is_max ? b : a, is_max ? a : b);
    IrValue *ord = choose_val(l, compare(l, is_max ? "fcmp_ogt" : "fcmp_olt", a, b), a, b);
    return choose_val(l, uno, op2(l, "fadd", a, b), choose_val(l, both_zero, z_res, ord));
}

static bool c_sig_matches(Low *l, const IrSig *sig, const CbType *ret_t, const CbType *const *arg_ts, uint32_t count) {
    const uint32_t want_res = ret_t->kind == CB_T_VOID ? 0u : 1u;
    if (!sig || sig->rep != IR_REP_C || sig->error || sig->async || sig->generics || sig->yield_count ||
        ir_sig_first_param(sig) != 0 || sig->param_count != count || sig->result_count != want_res)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        const TlInfo *info = tl_info(l->cx, sig->params[i].ty, NULL);
        if (ir_conv_is_addr(sig->params[i].conv) || !is_trivial(l, sig->params[i].ty) ||
            !info || !info->is.known || !info->fixed || info->size != arg_ts[i]->size)
            return false;
    }
    if (want_res) {
        const TlInfo *info = tl_info(l->cx, sig->results[0].ty, NULL);
        if (ir_conv_is_addr(sig->results[0].conv) || !is_trivial(l, sig->results[0].ty) ||
            !info || !info->is.known || !info->fixed || info->size != ret_t->size)
            return false;
    }
    return true;
}

static IrValue *call_c_extern(Low *l, const char *sym, const CbType *ret_t, const CbType *const *arg_ts,
                              IrValue *const *arg_vs, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (!arg_vs[i]) return NULL;
    IrFunc *callee = ir_find_func(l->m, sym);
    if (callee && !c_sig_matches(l, callee->sig, ret_t, arg_ts, count)) callee = NULL;
    if (!callee) {
        const Dcl *d = dcl_c_decl(l->cx, l->body->func, sv_from_cstr(sym));
        if (d) {
            const char *dsym = sym_foreign(l->cx, d);
            const TlFuncRef ref = {.decl = d, .entry = TL_ENTRY_SELF, .foreign = true};
            const IrSig *dsig = dsym && strcmp(dsym, sym) == 0 ? tl_sig_of(l->cx, ref) : NULL;
            if (c_sig_matches(l, dsig, ret_t, arg_ts, count)) callee = ir_func(l->m, sym, IR_EXTERNAL, dsig, d);
        }
    }
    if (!callee) {
        IrSlotTy params[4], result = {0};
        for (uint32_t i = 0; i < count; i++) params[i] = (IrSlotTy){.ty = scalar_ty(l, arg_ts[i]), .conv = IR_IN_TRIVIAL};
        if (ret_t->kind != CB_T_VOID) result = (IrSlotTy){.ty = scalar_ty(l, ret_t), .conv = IR_OUT_TRIVIAL};
        const IrSig *sig = ir_sig(l->cx, &(IrSig){.rep = IR_REP_C, .params = count ? params : NULL, .param_count = count,
                                                  .results = ret_t->kind != CB_T_VOID ? &result : NULL,
                                                  .result_count = ret_t->kind != CB_T_VOID ? 1u : 0u});
        callee = ir_func(l->m, sym, IR_EXTERNAL, sig, NULL);
    }
    if (!callee) return NULL;
    IrValue *call_args[4] = {0};
    for (uint32_t i = 0; i < count; i++) {
        call_args[i] = to_swift(l, arg_vs[i], callee->sig->params[i].ty);
        if (!call_args[i]) return NULL;
    }
    IrValue *res = irb_apply(&l->b, irb_func_ref(&l->b, callee), NULL, call_args, count, 0);
    if (ret_t->kind == CB_T_VOID) return NULL;
    return res ? from_swift(l, res, scalar_ty(l, ret_t)) : NULL;
}

static IrValue *lane_op(Low *l, StrView name, const CbType *of, IrValue *a, IrValue *b, IrValue *c) {
    if (sv_starts_with_cstr(name, "elementwise_")) {
        const StrView op = sv_make(name.ptr + 12, name.len - 12);
        if (sv_eq_cstr(op, "clzg") || sv_eq_cstr(op, "ctzg")) {
            IrValue *cnt = op2(l, sv_eq_cstr(op, "clzg") ? "int_ctlz" : "int_cttz", a, irb_int(&l->b, l->bit, 0));
            return b ? chosen(l, compare(l, "cmp_eq", a, int_value(l, of->size, 0)), b, cnt) : cnt;
        }
        if (of->kind == CB_T_INT) {
            if (sv_eq_cstr(op, "abs")) {
                IrValue *sign = op2(l, "ashr", a, int_value(l, of->size, of->size * 8 - 1));
                return op2(l, "sub", op2(l, "xor", a, sign), sign);
            }
            if (sv_eq_cstr(op, "min")) return chosen(l, compared(l, CB_OP_LT, of, a, b), a, b);
            if (sv_eq_cstr(op, "max")) return chosen(l, compared(l, CB_OP_GT, of, a, b), a, b);
            if (sv_eq_cstr(op, "popcount")) return op1(l, "int_ctpop", a);
            if (sv_eq_cstr(op, "bitreverse")) return bitreverse_val(l, a, of->size);
            if (sv_eq_cstr(op, "bswap")) return op1(l, "int_bswap", a);
            if (sv_eq_cstr(op, "add_sat")) return saturating_op(l, false, of, a, b);
            if (sv_eq_cstr(op, "sub_sat")) return saturating_op(l, true, of, a, b);
        } else {
            if (sv_eq_cstr(op, "roundeven")) return roundeven_val(l, a, of->size);
            if (sv_eq_cstr(op, "canonicalize")) return op2(l, "int_minnum", a, a);
            if (sv_eq_cstr(op, "maximum")) return ieee_minmax(l, true, of->size, a, b);
            if (sv_eq_cstr(op, "minimum")) return ieee_minmax(l, false, of->size, a, b);
            if (sv_eq_cstr(op, "fma")) return fused(l, a, b, false, c, false);
            static const struct { const char *name, *stem; } frows[] = {
                {"abs", "int_fabs"}, {"ceil", "int_ceil"}, {"floor", "int_floor"}, {"trunc", "int_trunc"},
                {"round", "int_round"}, {"rint", "int_rint"}, {"nearbyint", "int_nearbyint"}, {"sqrt", "int_sqrt"},
                {"sin", "int_sin"}, {"cos", "int_cos"}, {"exp", "int_exp"}, {"exp2", "int_exp2"},
                {"log", "int_log"}, {"log2", "int_log2"}, {"log10", "int_log10"},
                {"min", "int_minnum"}, {"max", "int_maxnum"}, {"copysign", "int_copysign"}, {"fmod", "frem"},
            };
            for (size_t i = 0; i < sizeof frows / sizeof *frows; i++)
                if (sv_eq_cstr(op, frows[i].name)) return b ? op2(l, frows[i].stem, a, b) : op1(l, frows[i].stem, a);
            static const struct { const char *name, *f64, *f32; uint32_t argc; } libms[] = {
                {"acos", "acos", "acosf", 1}, {"asin", "asin", "asinf", 1}, {"atan", "atan", "atanf", 1},
                {"tan", "tan", "tanf", 1}, {"sinh", "sinh", "sinhf", 1}, {"cosh", "cosh", "coshf", 1},
                {"tanh", "tanh", "tanhf", 1}, {"exp10", "__exp10", "__exp10f", 1},
                {"atan2", "atan2", "atan2f", 2}, {"pow", "pow", "powf", 2},
            };
            for (size_t i = 0; i < sizeof libms / sizeof *libms; i++) {
                if (!sv_eq_cstr(op, libms[i].name)) continue;
                const CbType *ts[2] = {of, of};
                IrValue *vs[2] = {a, b};
                return call_c_extern(l, of->size == 4 ? libms[i].f32 : libms[i].f64, of, ts, vs, libms[i].argc);
            }
        }
        return NO(l, "a function of the C compiler that is not translated");
    }
    static const struct { const char *name, *stem; } rows[] = {
        {"vabs", "int_fabs"}, {"vsqrt", "int_sqrt"}, {"vrnd", "int_trunc"}, {"vrndm", "int_floor"}, {"vrndp", "int_ceil"},
        {"vmaxnm", "int_maxnum"}, {"vminnm", "int_minnum"}, {"vrecpe", "int_aarch64_neon_frecpe"}, {"vrecps", "int_aarch64_neon_frecps"},
        {"vrsqrte", "int_aarch64_neon_frsqrte"}, {"vrsqrts", "int_aarch64_neon_frsqrts"},
    };
    if (of->kind == CB_T_INT) {
        if (sv_eq_cstr(name, "vmax")) return chosen(l, compared(l, CB_OP_GT, of, a, b), a, b);
        if (sv_eq_cstr(name, "vmin")) return chosen(l, compared(l, CB_OP_LT, of, a, b), a, b);
        IrValue *sign = op2(l, "ashr", a, int_value(l, of->size, of->size * 8 - 1));
        return op2(l, "sub", op2(l, "xor", a, sign), sign);
    }
    if (sv_eq_cstr(name, "vfma")) return fused(l, b, c, false, a, false);
    for (size_t i = 0; i < sizeof rows / sizeof *rows; i++)
        if (sv_eq_cstr(name, rows[i].name)) return b ? op2(l, rows[i].stem, a, b) : op1(l, rows[i].stem, a);
    return NO(l, "a function of the processor that is not translated");
}

static bool vector_builtin(Low *l, const CbNode *n, IrValue **out) {
    IrValue **in[3] = {0};
    for (uint32_t k = 0; k < n->kid_count; k++) if (!lanes(l, n->kids[k], in[k] = new_lanes(l, n))) return false;
    for (uint32_t i = 0; i < n->type->count; i++)
        out[i] = lane_op(l, n->text, n->type->of, in[0][i], in[1] ? in[1][i] : NULL, in[2] ? in[2][i] : NULL);
    return !l->failed;
}

static bool vector_unary(Low *l, const CbNode *n, IrValue **out) {
    IrValue **v = new_lanes(l, n);
    if (!lanes(l, n->kids[0], v)) return false;
    for (uint32_t i = 0; i < n->type->count; i++) {
        if (n->type->of->kind == CB_T_FLOAT) out[i] = op1(l, "fneg", v[i]);
        else if (n->op == CB_OP_NEG) out[i] = op2(l, "sub", int_value(l, n->type->of->size, 0), v[i]);
        else out[i] = op2(l, "xor", v[i], int_value(l, n->type->of->size, UINT64_MAX));
    }
    return !l->failed;
}

static bool shuffled(Low *l, const CbNode *n, IrValue **out) {
    const uint32_t half = (uint32_t)n->kids[0]->type->count;
    IrValue **from = ONE_NEW_N(l->cx->scratch, IrValue *, half * 2);
    for (uint32_t k = 0; k < n->kid_count; k++) if (!lanes(l, n->kids[k], from + k * half)) return false;
    for (uint32_t i = 0; i < n->type->count; i++) {
        const uint32_t at = (unsigned char)n->text.ptr[i];
        out[i] = from[at == 0xff ? 0 : at];
    }
    return true;
}

static bool lanes_inside(Low *l, const CbNode *n, IrValue **out) {
    const CbType *t = n->type;
    if (!is_computed(n)) return load_lanes(l, value(l, n), t, out);
    switch (n->kind) {
    case CB_BINARY: return vector_binary(l, n, out);
    case CB_UNARY: return vector_unary(l, n, out);
    case CB_SHUFFLE: return shuffled(l, n, out);
    case CB_BUILTIN: return vector_builtin(l, n, out);
    case CB_SPLAT:
        out[0] = value(l, n->kids[0]);
        for (uint32_t i = 1; i < t->count; i++) out[i] = out[0];
        return !l->failed;
    case CB_COMPOUND:
        for (uint32_t i = 0; i < t->count; i++) {
            const bool given = i < n->kid_count && n->kids[i]->kind != CB_ZERO;
            if (given) out[i] = value(l, n->kids[i]);
            else out[i] = t->of->kind == CB_T_FLOAT ? irb_float(&l->b, scalar_ty(l, t->of), 0) : int_value(l, t->of->size, 0);
        }
        return !l->failed;
    case CB_CONVERT: {
        const CbNode *kid = n->kids[0];
        IrValue **src = new_lanes(l, kid);
        if (!lanes(l, kid, src)) return false;
        for (uint32_t i = 0; i < t->count; i++) out[i] = convert_number(l, src[i], kid->type->of, t->of);
        return !l->failed;
    }
    default: {                                         /* BITS */
        const CbNode *kid = n->kids[0];
        IrValue *v = value(l, kid);
        if (kid->type->kind != CB_T_VECTOR) { store(l, v, scratch(l)); v = scratch(l); }
        return load_lanes(l, v, t, out);
    }
    }
}

static bool lanes(Low *l, const CbNode *n, IrValue **out) {
    if (!deeper(l)) return false;
    const bool ok = lanes_inside(l, n, out);
    l->depth--;
    return ok;
}

/* A vector that is computed, in memory of its own. */
static IrValue *vector_value(Low *l, const CbNode *n) {
    IrValue **v = new_lanes(l, n);
    if (!lanes(l, n, v)) return NULL;
    Slot s = {.alloc = allocate(l, bytes_ty(l, n->type->size, n->type->align), NULL)};
    IrValue *raw = slot_raw(l, &s);
    store_lanes(l, v, n->type, raw);
    return raw;
}

static IrValue *lane_value(Low *l, const CbNode *n) {
    if (!is_computed(n->kids[0])) return load_place(l, place_of(l, n), n->type);
    IrValue **v = new_lanes(l, n->kids[0]);
    return lanes(l, n->kids[0], v) ? v[n->index] : NULL;
}

static IrValue *assign_vector(Low *l, const CbNode *a, const CbNode *b) {
    if (a->kind != CB_SHUFFLE && !is_computed(b)) {
        IrValue *from = value(l, b), *into = place_raw(l, place_of(l, a));
        copy_memory(l, from, into, a->type->size);
        return into;
    }
    IrValue **v = new_lanes(l, a);
    if (!lanes(l, b, v)) return NULL;
    if (a->kind != CB_SHUFFLE) {
        IrValue *into = place_raw(l, place_of(l, a));
        store_lanes(l, v, a->type, into);
        return into;
    }
    IrValue *into = place_raw(l, place_of(l, a->kids[0]));
    for (uint32_t i = 0; i < a->type->count && into; i++)
        store(l, v[i], offset(l, into, (unsigned char)a->text.ptr[i] * a->type->of->size));
    return into;
}

/* The bits of a number or vector as a number. */
static IrValue *bits_value(Low *l, const CbNode *n) {
    IrValue *v = value(l, n->kids[0]);
    if (n->kids[0]->type->kind != CB_T_VECTOR) { store(l, v, scratch(l)); v = scratch(l); }
    return load(l, v, scalar_ty(l, n->type));
}

static IrValue *binary(Low *l, const CbNode *n) {
    const CbNode *a = n->kids[0], *b = n->kids[1];
    if (n->op == CB_OP_COMMA) { value(l, a); return value(l, b); }
    if (is_comparison(n)) return to(l, "zext", comparison(l, n), l->ints[2]);
    if (is_logical(n)) return logical(l, n);
    bool sum = n->op == CB_OP_ADD || n->op == CB_OP_SUB, minus = n->op == CB_OP_SUB;
    if (n->type->kind == CB_T_POINTER) return moved_pointer(l, minus, value(l, a), b, a->type->of->size);
    if (a->type->kind == CB_T_POINTER) {
        IrValue *v = op2(l, "sub", as_word(l, value(l, a)), as_word(l, value(l, b)));
        if (v && a->type->of->size > 1) v = op2(l, "sdiv", v, word_value(l, a->type->of->size));
        return to(l, "sextOrBitCast", v, l->ints[3]);
    }
    if (sum && n->type->kind == CB_T_FLOAT) return float_sum(l, minus, a, b);
    IrValue *left = value(l, a);
    return arithmetic(l, n->op, n->type, left, value(l, b));
}

static IrValue *unary(Low *l, const CbNode *n) {
    if (n->op == CB_OP_LNOT) {
        if (is_logical(n->kids[0])) return logical(l, n);
        return to(l, "zext", op2(l, "xor", truth(l, n->kids[0]), irb_int(&l->b, l->bit, -1)), l->ints[2]);
    }
    IrValue *v = value(l, n->kids[0]);
    if (!v) return NULL;
    if (n->type->kind == CB_T_FLOAT) return op1(l, "fneg", v);
    if (n->op == CB_OP_NEG) return op2(l, "sub", irb_int(&l->b, v->ty, 0), v);
    return op2(l, "xor", v, irb_int(&l->b, v->ty, -1));
}

static IrValue *assign_object(Low *l, const CbNode *n) {
    const CbNode *a = n->kids[0];
    if (a->kind != CB_LOCAL && a->kind != CB_PARAM) return NO(l, "an object that is stored outside of the function");
    IrValue *v = value(l, n->kids[1]);
    IrValue *owned = forgotten(l, retained(l, v, l->object));
    take_over(l, a->kind == CB_LOCAL ? local_slot(l, a->index) : &l->params[a->index], owned);
    return v;
}

static const Ty *atomic_int_ty(Low *l, uint64_t size) {
    return size == 16 ? ty_builtin(l->cx, "Int128") : int_ty(l, size);
}

static const char *atomic_order_name(const CbNode *order, bool for_load, bool for_store) {
    if (!order || order->kind != CB_INT) return "seqcst";
    switch (order->number) {
    case 0: return "monotonic";
    case 1: case 2: return for_store ? "seqcst" : "acquire";
    case 3: return for_load ? "seqcst" : "release";
    case 4: return for_load || for_store ? "seqcst" : "acqrel";
    default: return "seqcst";
    }
}

static IrValue *atomic_bits_of_value(Low *l, IrValue *v, const CbType *t, const Ty *ity) {
    if (!v) return NULL;
    if (cb_is_address(t)) return to(l, "truncOrBitCast", as_word(l, v), ity);
    if (t->kind == CB_T_RECORD) return load(l, v, ity);
    if (t->kind == CB_T_FLOAT) {
        store(l, v, scratch(l));
        return load(l, scratch(l), ity);
    }
    return v;
}

static IrValue *atomic_value_from_bits(Low *l, IrValue *bits, const CbType *t, uint32_t result_slot) {
    if (!bits) return NULL;
    if (cb_is_address(t)) return as_pointer(l, to(l, "truncOrBitCast", bits, l->word));
    if (t->kind == CB_T_RECORD) {
        IrValue *dst = slot_raw(l, local_slot(l, result_slot));
        store(l, bits, dst);
        return dst;
    }
    if (t->kind == CB_T_FLOAT) {
        store(l, bits, scratch(l));
        return load(l, scratch(l), scalar_ty(l, t));
    }
    return bits;
}

static const char *atomic_rmw_op_name(CbOp op) {
    switch (op) {
    case CB_OP_ADD: return "add";
    case CB_OP_SUB: return "sub";
    case CB_OP_AND: return "and";
    case CB_OP_OR: return "or";
    case CB_OP_XOR: return "xor";
    default: return NULL;
    }
}

static IrValue *c11_atomic_builtin_lower(Low *l, const CbNode *n, bool *matched) {
    const StrView nm = n->text;
    if (!sv_starts_with_cstr(nm, "c11_atomic_")) return NULL;
    *matched = true;
    const StrView op = sv_make(nm.ptr + 11, nm.len - 11);
    if (sv_eq_cstr(op, "signal_fence")) return NULL;
    if (sv_eq_cstr(op, "thread_fence")) {
        if (n->kids[0]->kind == CB_INT && n->kids[0]->number == 0) return NULL;
        const char *name = one_printf(l->cx->arena, "fence_%s", atomic_order_name(n->kids[0], false, false));
        irb_builtin(&l->b, name, NULL, NULL, NULL, 0);
        return NULL;
    }
    if (sv_eq_cstr(op, "is_lock_free")) {
        IrValue *sz = value(l, n->kids[0]);
        if (!sz) return NULL;
        IrValue *ok = compare(l, "cmp_eq", sz, int_value(l, 8, 1));
        static const uint64_t sizes[4] = {2, 4, 8, 16};
        for (size_t i = 0; i < 4; i++)
            ok = op2(l, "or", ok, compare(l, "cmp_eq", sz, int_value(l, 8, sizes[i])));
        return to(l, "zext", ok, l->ints[0]);
    }
    IrValue *obj = value(l, n->kids[0]);
    if (!obj) return NULL;
    if (sv_eq_cstr(op, "init")) {
        const CbType *plain = n->kids[1]->type;
        const Ty *ity = atomic_int_ty(l, plain->size);
        IrValue *v = value(l, n->kids[1]);
        store(l, atomic_bits_of_value(l, v, plain, ity), obj);
        return NULL;
    }
    if (sv_eq_cstr(op, "load")) {
        const CbType *plain = n->type;
        const Ty *ity = atomic_int_ty(l, plain->size);
        const char *name = one_printf(l->cx->arena, "atomicload_%s_%s", atomic_order_name(n->kids[1], true, false), ty_name(ity));
        IrValue *bits = builtin(l, name, ity, obj, NULL, NULL);
        return atomic_value_from_bits(l, bits, plain, n->index);
    }
    if (sv_eq_cstr(op, "store")) {
        const CbType *plain = n->kids[1]->type;
        const Ty *ity = atomic_int_ty(l, plain->size);
        IrValue *bits = atomic_bits_of_value(l, value(l, n->kids[1]), plain, ity);
        const char *name = one_printf(l->cx->arena, "atomicstore_%s_%s", atomic_order_name(n->kids[2], false, true), ty_name(ity));
        builtin(l, name, NULL, obj, bits, NULL);
        return NULL;
    }
    if (sv_eq_cstr(op, "exchange")) {
        const CbType *plain = n->type;
        const Ty *ity = atomic_int_ty(l, plain->size);
        IrValue *bits = atomic_bits_of_value(l, value(l, n->kids[1]), plain, ity);
        const char *name = one_printf(l->cx->arena, "atomicrmw_xchg_%s_%s", atomic_order_name(n->kids[2], false, false), ty_name(ity));
        IrValue *old = builtin(l, name, ity, obj, bits, NULL);
        return atomic_value_from_bits(l, old, plain, n->index);
    }
    if (sv_eq_cstr(op, "compare_exchange_strong") || sv_eq_cstr(op, "compare_exchange_weak")) {
        const bool weak = sv_eq_cstr(op, "compare_exchange_weak");
        const CbType *plain = n->kids[2]->type;
        const Ty *ity = atomic_int_ty(l, plain->size);
        IrValue *exp_ptr = value(l, n->kids[1]);
        IrValue *des_bits = atomic_bits_of_value(l, value(l, n->kids[2]), plain, ity);
        if (!exp_ptr || !des_bits) return NULL;
        IrValue *exp_bits = load(l, exp_ptr, ity);
        const TyElem elems[2] = {{.type = ity}, {.type = l->bit}};
        const Ty *pair_ty = ty_tuple(l->cx, elems, 2);
        const char *name = one_printf(l->cx->arena, "cmpxchg_%s_%s%s_%s",
                                      atomic_order_name(n->kids[3], false, false),
                                      atomic_order_name(n->kids[4], true, false),
                                      weak ? "_weak" : "", ty_name(ity));
        IrValue *pair = builtin(l, name, pair_ty, obj, exp_bits, des_bits);
        if (!pair) return NULL;
        uint32_t count = 0;
        IrValue *const *parts = irb_destructure(&l->b, pair, &count);
        IrValue *old_bits = parts[0], *ok_bit = parts[1];
        IrBlock *fail_bb = irb_block(&l->b), *done_bb = irb_block(&l->b);
        irb_cond_br(&l->b, ok_bit, done_bb, fail_bb);
        irb_at(&l->b, fail_bb);
        store(l, old_bits, exp_ptr);
        irb_br(&l->b, done_bb, NULL, 0);
        irb_at(&l->b, done_bb);
        return to(l, "zext", ok_bit, l->ints[0]);
    }
    if (sv_starts_with_cstr(op, "fetch_")) {
        const CbType *plain = n->type;
        const Ty *ity = atomic_int_ty(l, plain->size);
        IrValue *rhs = value(l, n->kids[1]);
        if (!rhs) return NULL;
        if (plain->kind == CB_T_POINTER) {
            rhs = to(l, "truncOrBitCast", rhs, ity);
            if (plain->of->size > 1) rhs = op2(l, "mul", rhs, int_value(l, 8, plain->of->size));
        }
        const char *rmw = arena_copy_bytes(l->cx->arena, op.ptr + 6, op.len - 6);
        const char *name = one_printf(l->cx->arena, "atomicrmw_%s_%s_%s", rmw, atomic_order_name(n->kids[2], false, false), ty_name(ity));
        IrValue *old = builtin(l, name, ity, obj, rhs, NULL);
        return atomic_value_from_bits(l, old, plain, n->index);
    }
    return NO(l, "a C11 atomic builtin that is not translated");
}

static IrValue *assign(Low *l, const CbNode *n) {
    const CbNode *a = n->kids[0], *b = n->kids[1];
    const CbType *t = a->type, *calc = n->calc;
    if (t->is_atomic) {
        const CbType *plain = n->type;
        const Ty *ity = atomic_int_ty(l, plain->size);
        IrValue *addr = place_raw(l, place_of(l, a));
        if (n->op == CB_OP_NONE) {
            IrValue *v = value(l, b);
            IrValue *bits = atomic_bits_of_value(l, v, plain, ity);
            const char *name = one_printf(l->cx->arena, "atomicstore_seqcst_%s", ty_name(ity));
            builtin(l, name, NULL, addr, bits, NULL);
            return v;
        }
        const char *rmw = atomic_rmw_op_name(n->op);
        if (!rmw) return NO(l, "this compound assignment on an atomic type");
        IrValue *rhs = value(l, b);
        if (!rhs) return NULL;
        if (plain->kind == CB_T_POINTER) {
            rhs = to(l, "truncOrBitCast", rhs, ity);
            if (plain->of->size > 1) rhs = op2(l, "mul", rhs, int_value(l, 8, plain->of->size));
        }
        const char *name = one_printf(l->cx->arena, "atomicrmw_%s_seqcst_%s", rmw, ty_name(ity));
        IrValue *old = builtin(l, name, ity, addr, rhs, NULL);
        IrValue *res = n->index ? old : op2(l, rmw, old, rhs);
        return atomic_value_from_bits(l, res, plain, UINT32_MAX);
    }
    if (n->op == CB_OP_NONE) {
        if (t->kind == CB_T_OBJECT) return assign_object(l, n);
        if (t->kind == CB_T_VECTOR) return assign_vector(l, a, b);
        if (t->kind == CB_T_RECORD) {                  /* for a struct the stock compiler begins with the place */
            IrValue *into = place_raw(l, place_of(l, a));
            copy_memory(l, value(l, b), into, t->size);
            return into;
        }
        IrValue *v = value(l, b);
        Place p = place_of(l, a);
        store_place(l, v, p, t);
        return p.bits ? load_bits(l, p.raw, p.bits) : v;
    }
    bool sum = n->op == CB_OP_ADD || n->op == CB_OP_SUB, minus = n->op == CB_OP_SUB, is_float = calc->kind == CB_T_FLOAT;
    if (is_float && sum && !l->body->apart && hides_product(b)) {         /* what is added is computed first, and only then is `a` read */
        bool negative;
        const CbNode *mul = product(b, &negative);
        if (!mul) return NO(l, "a product behind a comma");
        IrValue *x = value(l, mul->kids[0]), *y = value(l, mul->kids[1]);
        Place p = place_of(l, a);
        IrValue *old = load_place(l, p, t);
        IrValue *wide = old ? convert_number(l, old, t, calc) : NULL;
        IrValue *v = fused(l, x, y, minus != negative, wide, false);
        v = v ? convert_number(l, v, calc, t) : NULL;
        store_place(l, v, p, t);
        return v;
    }
    IrValue *right = b->kind == CB_INT ? NULL : value(l, b);
    if (b->kind != CB_INT && !right) return NULL;
    Place p = place_of(l, a);
    IrValue *old = load_place(l, p, t), *v;
    if (!old) return NULL;
    if (calc->kind == CB_T_POINTER) {
        if (b->kind == CB_INT) {
            v = moved_pointer(l, minus, old, b, t->of->size);
        } else {
            IrValue *by = op2(l, "mul", to(l, "truncOrBitCast", right, l->word), word_value(l, t->of->size));
            if (minus) by = op2(l, "sub", word_value(l, 0), by);
            v = offset_by(l, old, by);
        }
    } else {
        if (!right) right = value(l, b);
        v = arithmetic(l, n->op, calc, convert_number(l, old, t, calc), right);
        if (t->kind == CB_T_BOOL && v && calc->kind != CB_T_FLOAT)
            v = to(l, "zext", compare(l, "cmp_ne", v, irb_int(&l->b, v->ty, 0)), l->ints[0]);
        else if (t->kind == CB_T_BOOL)
            return NO(l, "a bool that is computed with floating point numbers");
        else v = v ? convert_number(l, v, calc, t) : NULL;
    }
    store_place(l, v, p, t);
    if (n->index) return old;
    return p.bits ? load_bits(l, p.raw, p.bits) : v;
}

/* Puts a value into memory that holds nothing yet. */
static bool initialize(Low *l, const CbNode *n, IrValue *raw);

static bool has_gaps(const CbNode *n) {
    if (n->kind == CB_ZERO) return true;
    if (n->kind != CB_COMPOUND) return false;
    const CbType *t = n->type;
    uint64_t parts = t->kind != CB_T_RECORD ? t->count : t->is_union ? 1 : t->field_count;
    if (n->kid_count < parts) return true;
    if (t->is_union && parts && n->kid_count && n->kids[0]->type->size < t->size) return true;
    for (uint32_t i = 0; i < n->kid_count; i++) if (has_gaps(n->kids[i])) return true;
    return false;
}

static bool fill(Low *l, const CbNode *n, IrValue *raw) {
    const CbType *t = n->type;
    for (uint32_t i = 0; i < n->kid_count && raw; i++) {
        const CbNode *kid = n->kids[i];
        const CbField *f = t->kind != CB_T_RECORD ? NULL : &t->fields[t->is_union ? (uint32_t)n->op : i];
        IrValue *at = offset(l, raw, f ? f->offset : i * t->of->size);
        if (kid->kind == CB_ZERO) continue;
        if (kid->kind == CB_COMPOUND) { if (!fill(l, kid, at)) return false; continue; }
        if (cb_holds_object(kid->type)) return NO(l, "a struct that holds objects") != NULL;
        if (f && f->bits) store_bits(l, value(l, kid), at, f);
        else if (!initialize(l, kid, at)) return false;
    }
    return !l->failed;
}

static bool has_bits(const CbType *t) {
    if (t->kind != CB_T_RECORD) return false;
    for (uint32_t i = 0; i < t->field_count; i++) if (t->fields[i].bits || has_bits(t->fields[i].type)) return true;
    return false;
}

static bool initialize(Low *l, const CbNode *n, IrValue *raw) {
    if (!raw) return false;
    if (is_computed(n)) {
        IrValue **v = new_lanes(l, n);
        if (lanes(l, n, v)) store_lanes(l, v, n->type, raw);
        return !l->failed;
    }
    if (n->kind == CB_COMPOUND || n->kind == CB_ZERO) {
        if ((has_gaps(n) || has_bits(n->type)) && !zero_memory(l, raw, n->type->size)) return false;
        return n->kind == CB_ZERO || fill(l, n, raw);
    }
    store_place(l, value(l, n), (Place){.raw = raw}, n->type);
    return !l->failed;
}

static IrValue *compound(Low *l, const CbNode *n) {
    if (n->index == UINT32_MAX) return NO(l, "a value in braces here");
    Slot *s = local_slot(l, n->index);
    IrValue *raw = s ? slot_raw(l, s) : NULL;
    return raw && initialize(l, n, raw) ? raw : NULL;
}

/* ---- Calls ---- */

typedef struct Arg { IrValue *v; bool destroy; } Arg;

static bool argument(Low *l, const CbNode *n, const IrSlotTy *slot, Arg *out) {
    const CbType *t = n->type;
    IrValue *v = value(l, n);
    if (!v || !same_size(l, slot->ty, t)) return false;
    if (ir_conv_is_addr(slot->conv)) return UNKNOWN(l, "a parameter that is passed as an address") != NULL;
    if (is_trivial(l, slot->ty)) {
        if (t->kind == CB_T_OBJECT) return UNKNOWN(l, "an object that Swift does not count") != NULL;
        out->v = cb_is_scalar(t) ? to_swift(l, v, slot->ty) : load(l, v, slot->ty);
        return out->v != NULL;
    }
    if (!cb_is_address(t)) return UNKNOWN(l, "a struct that Swift counts references in") != NULL;
    if (slot->conv == IR_IN_OWNED && t->kind == CB_T_POINTER)
        return NO(l, "a function that releases its parameter") != NULL;
    out->v = retained(l, v, slot->ty);
    out->destroy = slot->conv != IR_IN_OWNED;
    return out->v != NULL;
}

/* What a call gave, as C has it. */
static IrValue *taken_result(Low *l, const CbNode *n, IrValue *v, IrConv conv) {
    const CbType *t = n->type;
    if (is_memory(t)) {
        if (!is_trivial(l, v->ty)) return UNKNOWN(l, "a struct that Swift counts references in");
        Slot *s = local_slot(l, n->index);
        IrValue *raw = s ? slot_raw(l, s) : NULL;
        store(l, v, raw);
        return raw;
    }
    if (is_trivial(l, v->ty))
        return t->kind == CB_T_OBJECT ? UNKNOWN(l, "an object that Swift does not count") : from_swift(l, v, scalar_ty(l, t));
    if (!cb_is_address(t)) return UNKNOWN(l, "a result whose ownership is not known");
    if (v->own == IR_UNOWNED) v = irb_copy(&l->b, v);
    IrValue *raw = forgotten(l, v);
    if (t->kind == CB_T_POINTER && conv == IR_OUT_OWNED) return raw;            /* C counts for itself */
    Slot own = {0};
    Slot *s = t->kind == CB_T_OBJECT ? local_slot(l, n->index) : &own;
    if (s == &own) make_owner(l, s);
    take_over(l, s, raw);
    return raw;
}

static bool is_plain_c_scalar(const CbType *t) {
    if (t->kind == CB_T_BOOL || t->kind == CB_T_POINTER) return true;
    if (t->kind == CB_T_INT) return t->size == 1 || t->size == 2 || t->size == 4 || t->size == 8;
    if (t->kind == CB_T_FLOAT) return t->size == 2 || t->size == 4 || t->size == 8;
    return false;
}

static AbiForeignSlot c_foreign_slot(const CbType *t) {
    if (t->kind == CB_T_INT && t->size < 4)
        return (AbiForeignSlot){.kind = t->is_signed ? ABI_F_SIGNED : ABI_F_UNSIGNED};
    if (t->kind == CB_T_BOOL)
        return (AbiForeignSlot){.kind = ABI_F_UNSIGNED};
    return (AbiForeignSlot){.kind = ABI_F_AUTO};
}

static Dcl *extern_c_func_decl(OneCx *cx, const char *symbol) {
    AstAttr *attr = ONE_NEW(cx->arena, AstAttr);
    attr->name = sv_from_cstr("_extern");
    AstDecl *ast = ONE_NEW(cx->arena, AstDecl);
    ast->kind = DECL_FUNC;
    ast->attrs = (AstAttrList){.items = attr, .count = 1};
    Dcl *ext = ONE_NEW(cx->arena, Dcl);
    ext->kind = DCL_FUNC;
    ext->access = DCL_PRIVATE;
    ext->name = sv_from_cstr(symbol);
    ext->ast = ast;
    ext->file = UINT32_MAX;
    return ext;
}

static IrValue *apply_scalar(Low *l, const CbNode *n, IrValue *target, const IrSig *sig) {
    const uint32_t count = n->kid_count - 1;
    IrValue **all = ONE_NEW_N(l->cx->scratch, IrValue *, count + 1);
    all[0] = target;
    for (uint32_t i = 0; i < count; i++) {
        IrValue *v = value(l, n->kids[i + 1]);
        if (!v) return NULL;
        if (v->ty != sig->params[i].ty) return UNKNOWN(l, "a signature that does not fit");
        all[i + 1] = v;
    }
    if (!sig->foreign->variadic) return irb_apply(&l->b, target, NULL, all + 1, count, 0);
    IrInst *inst = irb_inst(&l->b, IR_APPLY_OP, all, count + 1, &(IrAttrs){.sig = sig}, NULL, 0);
    return inst && inst->result_count ? inst->results[0] : NULL;
}

/* C function pointers carry no context. Recover the call convention from the prototype, including the
 * extension of small integers and the boundary between fixed and promoted variadic arguments. */
static IrValue *scalar_call(Low *l, const CbNode *n, const CbNode *f) {
    const bool indirect = f->type->kind == CB_T_POINTER;
    const CbType *ft = indirect ? f->type->of : f->type;
    if (ft->kind != CB_T_FUNC || (!indirect && f->kind != CB_GLOBAL)) return NO(l, "an unknown callable expression");
    uint32_t fixed = ft->param_count, count = n->kid_count - 1;
    if (count < fixed || (!ft->variadic && count != fixed)) return NO(l, "a call with the wrong number of arguments");
    if (ft->of->kind != CB_T_VOID && !is_plain_c_scalar(ft->of))
        return NO(l, "a call returning a non-scalar");
    for (uint32_t i = 0; i < fixed; i++)
        if (!is_plain_c_scalar(ft->params[i])) return NO(l, "a fixed parameter that is no scalar");
    for (uint32_t i = fixed; i < count; i++)
        if (!is_plain_c_scalar(n->kids[i + 1]->type)) return NO(l, "a variadic argument that is no scalar");

    const char *symbol = indirect ? NULL : one_printf(l->cx->arena, "%.*s", (int)f->text.len, f->text.ptr);
    IrFunc *callee = symbol ? ir_find_func(l->m, symbol) : NULL;
    const IrSig *decl_sig = NULL;
    if (callee) {
        decl_sig = callee->sig;
        if (!decl_sig || decl_sig->rep != IR_REP_C || !decl_sig->foreign || !decl_sig->foreign->variadic ||
            decl_sig->param_count != fixed || decl_sig->result_count != (ft->of->kind == CB_T_VOID ? 0u : 1u) ||
            (decl_sig->result_count && decl_sig->results[0].ty != scalar_ty(l, ft->of)))
            return UNKNOWN(l, "a signature that does not fit");
    } else {
        IrSlotTy *dparams = fixed ? ONE_NEW_N(l->cx->arena, IrSlotTy, fixed) : NULL;
        AbiForeignSlot *dfslots = fixed ? ONE_NEW_N(l->cx->arena, AbiForeignSlot, fixed) : NULL;
        for (uint32_t i = 0; i < fixed; i++) {
            dparams[i] = (IrSlotTy){.ty = scalar_ty(l, ft->params[i]), .conv = IR_IN_TRIVIAL};
            dfslots[i] = c_foreign_slot(ft->params[i]);
        }
        uint32_t rcount = ft->of->kind == CB_T_VOID ? 0u : 1u;
        IrSlotTy *dres = rcount ? ONE_NEW(l->cx->arena, IrSlotTy) : NULL;
        if (dres) *dres = (IrSlotTy){.ty = scalar_ty(l, ft->of), .conv = IR_OUT_TRIVIAL};
        AbiForeign *dforeign = ONE_NEW(l->cx->arena, AbiForeign);
        *dforeign = (AbiForeign){
            .params = dfslots,
            .result = rcount ? c_foreign_slot(ft->of) : (AbiForeignSlot){0},
            .fixed_args = fixed,
            .variadic = ft->variadic,
        };
        decl_sig = ir_sig(l->cx, &(IrSig){
            .rep = IR_REP_C,
            .foreign = dforeign,
            .params = dparams,
            .param_count = fixed,
            .results = dres,
            .result_count = rcount,
        });
        if (!decl_sig) return NULL;
        if (symbol) {
            callee = ir_func(l->m, symbol, IR_EXTERNAL, decl_sig, extern_c_func_decl(l->cx, symbol));
            if (!callee) return NULL;
        }
    }
    IrValue *target = indirect ? to_swift(l, value(l, f), ty_lfunc(l->cx, decl_sig)) : irb_func_ref(&l->b, callee);
    if (!target) return NULL;
    if (!ft->variadic) return apply_scalar(l, n, target, decl_sig);

    IrSlotTy *cparams = count ? ONE_NEW_N(l->cx->arena, IrSlotTy, count) : NULL;
    AbiForeignSlot *cfslots = count ? ONE_NEW_N(l->cx->arena, AbiForeignSlot, count) : NULL;
    for (uint32_t i = 0; i < fixed; i++) {
        cparams[i] = decl_sig->params[i];
        cfslots[i] = decl_sig->foreign->params ? decl_sig->foreign->params[i] : c_foreign_slot(ft->params[i]);
    }
    for (uint32_t i = fixed; i < count; i++) {
        const CbType *at = n->kids[i + 1]->type;
        if (at->size < 4 || (at->kind == CB_T_FLOAT && at->size < 8))
            return NO(l, "a variadic argument that is not promoted");
        cparams[i] = (IrSlotTy){.ty = scalar_ty(l, at), .conv = IR_IN_TRIVIAL};
        cfslots[i] = c_foreign_slot(at);
    }
    AbiForeign *cforeign = ONE_NEW(l->cx->arena, AbiForeign);
    *cforeign = (AbiForeign){
        .params = cfslots,
        .result = decl_sig->foreign->result,
        .fixed_args = fixed,
        .variadic = true,
    };
    const IrSig *call_sig = ir_sig(l->cx, &(IrSig){
        .rep = IR_REP_C,
        .foreign = cforeign,
        .params = cparams,
        .param_count = count,
        .results = decl_sig->results,
        .result_count = decl_sig->result_count,
    });

    return call_sig ? apply_scalar(l, n, target, call_sig) : NULL;
}

static IrValue *inline_call(Low *l, const CbNode *n, StrView name) {
    if (l->depth > 32) return NO(l, "inline C helper nested too deeply");
    const CbBody *callee = cb_parse_named(l->cx, l->body->func, name);
    if (!callee) return NULL;
    const uint32_t pcount = n->kid_count - 1;
    if (callee->type->param_count != pcount) return UNKNOWN(l, "a signature that does not fit");
    Slot *pslots = ONE_NEW_N(l->cx->scratch, Slot, pcount + 1);
    for (uint32_t i = 0; i < pcount; i++) {
        const CbType *pt = callee->type->params[i];
        if (cb_is_scalar(pt)) {
            IrValue *v = value(l, n->kids[i + 1]);
            if (!v) return NULL;
            pslots[i].alloc = allocate(l, scalar_ty(l, pt), NULL);
            store_place(l, v, (Place){.addr = pslots[i].alloc}, pt);
        } else if (pt->size) {
            IrValue *raw = value(l, n->kids[i + 1]);
            if (!raw) return NULL;
            pslots[i].alloc = allocate(l, bytes_ty(l, pt->size, pt->align), NULL);
            store_place(l, raw, (Place){.raw = slot_raw(l, &pslots[i])}, pt);
        } else {
            pslots[i].alloc = allocate(l, int_ty(l, 1), NULL);
        }
    }
    const CbType *rt = callee->type->of;
    Slot res = {0};
    if (rt->kind != CB_T_VOID) {
        if (cb_is_scalar(rt)) res.alloc = allocate(l, scalar_ty(l, rt), NULL);
        else if (rt->size) res.alloc = allocate(l, bytes_ty(l, rt->size, rt->align), NULL);
        else res.alloc = allocate(l, int_ty(l, 1), NULL);
    }
    const CbBody *saved_body = l->body;
    Slot *saved_params = l->params, *saved_locals = l->locals, saved_result = l->result;
    Label saved_exit = l->exit;
    const Target *saved_target = l->target;
    Switch *saved_cases = l->cases;
    l->depth++;
    l->body = callee;
    l->params = pslots;
    l->locals = ONE_NEW_N(l->cx->scratch, Slot, callee->local_count + 1);
    l->result = res;
    l->exit = (Label){0};
    l->target = NULL;
    l->cases = NULL;
    bool ok = statement(l, callee->root);
    place(l, &l->exit);
    l->depth--;
    l->body = saved_body;
    l->params = saved_params;
    l->locals = saved_locals;
    l->result = saved_result;
    l->exit = saved_exit;
    l->target = saved_target;
    l->cases = saved_cases;
    if (!ok || l->failed || !l->b.block || rt->kind == CB_T_VOID) return NULL;
    return cb_is_scalar(rt) ? irb_load(&l->b, res.alloc, 0) : slot_raw(l, &res);
}

static IrValue *call(Low *l, const CbNode *n) {
    const CbNode *f = n->kids[0];
    if (f->kind == CB_DEREF && f->type->kind == CB_T_FUNC) f = f->kids[0];
    if (f->type->kind != CB_T_FUNC || f->kind != CB_GLOBAL || f->type->variadic) return scalar_call(l, n, f);
    if (!dcl_c_decl(l->cx, l->body->func, f->text)) return inline_call(l, n, f->text);
    IrFunc *callee = function(l, f);
    if (!callee) return NULL;
    const IrSig *sig = callee->sig;
    uint32_t count = n->kid_count - 1;
    const bool is_noreturn = n->type->kind == CB_T_VOID && sig->result_count == 1u &&
                             ty_is_never(l->cx, sig->results[0].ty);
    if (sig->rep != IR_REP_C || sig->param_count != count || ir_sig_first_param(sig) != 0 || sig->error || sig->async ||
        sig->generics || (!is_noreturn && sig->result_count != (n->type->kind == CB_T_VOID ? 0u : 1u)))
        return UNKNOWN(l, "a signature that does not fit");
    if (sig->result_count && !is_noreturn && !same_size(l, sig->results[0].ty, n->type)) return NULL;
    Arg *args = ONE_NEW_N(l->cx->scratch, Arg, count ? count : 1);
    IrValue **values = ONE_NEW_N(l->cx->scratch, IrValue *, count ? count : 1);
    for (uint32_t i = 0; i < count; i++) {
        if (!argument(l, n->kids[i + 1], &sig->params[i], &args[i])) return NULL;
        values[i] = args[i].v;
    }
    IrValue *v = irb_apply(&l->b, irb_func_ref(&l->b, callee), NULL, values, count, 0);
    IrValue *result = !v ? NULL : is_noreturn ? v : taken_result(l, n, v, sig->results[0].conv);
    for (uint32_t i = count; i-- > 0;) if (args[i].destroy) irb_destroy(&l->b, args[i].v);
    return result;
}

static void trap_if(Low *l, IrValue *cond) {
    if (!cond || !l->b.block) return;
    IrBlock *bad = irb_block(&l->b), *good = irb_block(&l->b);
    irb_cond_br(&l->b, cond, bad, good);
    irb_at(&l->b, bad);
    irb_builtin(&l->b, "int_trap", NULL, NULL, NULL, 0);
    irb_unreachable(&l->b);
    irb_at(&l->b, good);
}

static IrValue *copied_memory(Low *l, const CbNode *n, const char *name, bool end_ptr) {
    IrValue *v[4] = {0};
    for (uint32_t i = 0; i < n->kid_count; i++) if (!(v[i] = value(l, n->kids[i]))) return NULL;
    if (!l->b.block) return v[0];
    bool fits = n->kid_count == 4 && n->kids[2]->kind == CB_INT && n->kids[3]->kind == CB_INT &&
                n->kids[2]->number <= n->kids[3]->number;
    if (n->kid_count == 4 && !fits) trap_if(l, compare(l, "cmp_ugt", v[2], v[3]));
    IrValue *args[] = {v[0], v[1], v[2], irb_int(&l->b, l->bit, 0)};
    irb_builtin(&l->b, name, NULL, NULL, args, 4);
    return end_ptr ? offset_by(l, v[0], to(l, "truncOrBitCast", v[2], l->word)) : v[0];
}

static void emit_memset(Low *l, IrValue *dst, IrValue *byte, IrValue *len) {
    if (!dst || !byte || !len || !l->b.block) return;
    IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *done = irb_block(&l->b);
    IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
    IrValue *zero = int_value(l, 8, 0);
    irb_br(&l->b, hdr, &zero, 1);
    irb_at(&l->b, hdr);
    irb_cond_br(&l->b, compare(l, "cmp_ult", idx, len), body, done);
    irb_at(&l->b, body);
    store(l, byte, offset_by(l, dst, to(l, "truncOrBitCast", idx, l->word)));
    IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
    irb_br(&l->b, hdr, &next, 1);
    irb_at(&l->b, done);
}

static IrValue *emit_strlen(Low *l, IrValue *s, IrValue *limit) {
    if (!s || !l->b.block) return NULL;
    IrBlock *hdr = irb_block(&l->b), *check = limit ? irb_block(&l->b) : NULL, *step = irb_block(&l->b), *done = irb_block(&l->b);
    IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
    IrValue *zero = int_value(l, 8, 0);
    irb_br(&l->b, hdr, &zero, 1);
    irb_at(&l->b, hdr);
    if (limit) {
        irb_cond_br(&l->b, compare(l, "cmp_ult", idx, limit), check, done);
        irb_at(&l->b, check);
    }
    IrValue *ch = load(l, offset_by(l, s, to(l, "truncOrBitCast", idx, l->word)), l->ints[0]);
    irb_cond_br(&l->b, compare(l, "cmp_ne", ch, int_value(l, 1, 0)), step, done);
    irb_at(&l->b, step);
    IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
    irb_br(&l->b, hdr, &next, 1);
    irb_at(&l->b, done);
    return idx;
}

static IrValue *emit_memcmp(Low *l, IrValue *a, IrValue *b, IrValue *len) {
    if (!a || !b || !len || !l->b.block) return NULL;
    IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *step = irb_block(&l->b);
    IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
    Join j = {.ty = l->ints[2]};
    IrValue *zero = int_value(l, 8, 0);
    irb_br(&l->b, hdr, &zero, 1);
    irb_at(&l->b, hdr);
    IrBlock *eq_done = irb_block(&l->b);
    irb_cond_br(&l->b, compare(l, "cmp_ult", idx, len), body, eq_done);
    irb_at(&l->b, eq_done);
    bring(l, &j, int_value(l, 4, 0));
    irb_at(&l->b, body);
    IrValue *w = to(l, "truncOrBitCast", idx, l->word);
    IrValue *ca = to(l, "zext", load(l, offset_by(l, a, w), l->ints[0]), l->ints[2]);
    IrValue *cb = to(l, "zext", load(l, offset_by(l, b, w), l->ints[0]), l->ints[2]);
    IrBlock *diff_b = irb_block(&l->b);
    irb_cond_br(&l->b, compare(l, "cmp_ne", ca, cb), diff_b, step);
    irb_at(&l->b, diff_b);
    bring(l, &j, op2(l, "sub", ca, cb));
    irb_at(&l->b, step);
    IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
    irb_br(&l->b, hdr, &next, 1);
    return meet(l, &j);
}

static IrValue *emit_strcmp(Low *l, IrValue *a, IrValue *b, IrValue *limit, bool fold_case) {
    if (!a || !b || !l->b.block) return NULL;
    IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *step = irb_block(&l->b), *diff_b = irb_block(&l->b);
    IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
    Join j = {.ty = l->ints[2]};
    IrValue *zero = int_value(l, 8, 0);
    irb_br(&l->b, hdr, &zero, 1);
    irb_at(&l->b, hdr);
    if (limit) {
        IrBlock *eq_done = irb_block(&l->b);
        irb_cond_br(&l->b, compare(l, "cmp_ult", idx, limit), body, eq_done);
        irb_at(&l->b, eq_done);
        bring(l, &j, int_value(l, 4, 0));
        irb_at(&l->b, body);
    } else {
        irb_br(&l->b, body, NULL, 0);
        irb_at(&l->b, body);
    }
    IrValue *w = to(l, "truncOrBitCast", idx, l->word);
    IrValue *ca = to(l, "zext", load(l, offset_by(l, a, w), l->ints[0]), l->ints[2]);
    IrValue *cb = to(l, "zext", load(l, offset_by(l, b, w), l->ints[0]), l->ints[2]);
    if (fold_case) {
        IrValue *ia = op2(l, "and", compare(l, "cmp_uge", ca, int_value(l, 4, 'A')), compare(l, "cmp_ule", ca, int_value(l, 4, 'Z')));
        IrValue *ib = op2(l, "and", compare(l, "cmp_uge", cb, int_value(l, 4, 'A')), compare(l, "cmp_ule", cb, int_value(l, 4, 'Z')));
        ca = chosen(l, ia, op2(l, "or", ca, int_value(l, 4, 32)), ca);
        cb = chosen(l, ib, op2(l, "or", cb, int_value(l, 4, 32)), cb);
    }
    IrValue *stop = op2(l, "or", compare(l, "cmp_ne", ca, cb), compare(l, "cmp_eq", ca, int_value(l, 4, 0)));
    irb_cond_br(&l->b, stop, diff_b, step);
    irb_at(&l->b, diff_b);
    bring(l, &j, op2(l, "sub", ca, cb));
    irb_at(&l->b, step);
    IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
    irb_br(&l->b, hdr, &next, 1);
    return meet(l, &j);
}

static IrValue *emit_in_set(Low *l, IrValue *set, IrValue *ch) {
    IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *step = irb_block(&l->b), *yes = irb_block(&l->b), *no_ = irb_block(&l->b);
    IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
    Join j = {.ty = l->bit};
    IrValue *zero = int_value(l, 8, 0);
    irb_br(&l->b, hdr, &zero, 1);
    irb_at(&l->b, hdr);
    IrValue *sc = load(l, offset_by(l, set, to(l, "truncOrBitCast", idx, l->word)), l->ints[0]);
    irb_cond_br(&l->b, compare(l, "cmp_eq", sc, int_value(l, 1, 0)), no_, body);
    irb_at(&l->b, no_);
    bring(l, &j, irb_int(&l->b, l->bit, 0));
    irb_at(&l->b, body);
    irb_cond_br(&l->b, compare(l, "cmp_eq", sc, ch), yes, step);
    irb_at(&l->b, yes);
    bring(l, &j, irb_int(&l->b, l->bit, 1));
    irb_at(&l->b, step);
    IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
    irb_br(&l->b, hdr, &next, 1);
    return meet(l, &j);
}

static void emit_memcpy_raw(Low *l, IrValue *dst, IrValue *src, IrValue *len) {
    IrValue *args[] = {dst, src, len, irb_int(&l->b, l->bit, 0)};
    irb_builtin(&l->b, "int_memcpy_RawPointer_RawPointer_Int64", NULL, NULL, args, 4);
}

static IrValue *memory_string_builtin(Low *l, const CbNode *n, bool *matched) {
    const StrView nm = n->text;
    if (sv_eq_cstr(nm, "memcpy")) { *matched = true; return copied_memory(l, n, "int_memcpy_RawPointer_RawPointer_Int64", false); }
    if (sv_eq_cstr(nm, "memmove")) { *matched = true; return copied_memory(l, n, "int_memmove_RawPointer_RawPointer_Int64", false); }
    if (sv_eq_cstr(nm, "mempcpy")) { *matched = true; return copied_memory(l, n, "int_memcpy_RawPointer_RawPointer_Int64", true); }
    if (sv_eq_cstr(nm, "memset") || sv_eq_cstr(nm, "bzero")) {
        *matched = true;
        const bool bz = sv_eq_cstr(nm, "bzero");
        IrValue *dst = value(l, n->kids[0]);
        IrValue *byte = bz ? int_value(l, 1, 0) : to(l, "trunc", value(l, n->kids[1]), l->ints[0]);
        IrValue *len = value(l, n->kids[bz ? 1 : 2]);
        IrValue *obj = !bz && n->kid_count == 4 ? value(l, n->kids[3]) : NULL;
        if (!dst || !byte || !len || !l->b.block) return bz ? NULL : dst;
        if (obj) trap_if(l, compare(l, "cmp_ugt", len, obj));
        emit_memset(l, dst, byte, len);
        return bz ? NULL : dst;
    }
    if (sv_eq_cstr(nm, "memcmp")) {
        *matched = true;
        IrValue *a = value(l, n->kids[0]), *b = value(l, n->kids[1]), *len = value(l, n->kids[2]);
        return emit_memcmp(l, a, b, len);
    }
    if (sv_eq_cstr(nm, "memchr")) {
        *matched = true;
        IrValue *s = value(l, n->kids[0]), *c = to(l, "trunc", value(l, n->kids[1]), l->ints[0]), *len = value(l, n->kids[2]);
        if (!s || !c || !len || !l->b.block) return NULL;
        IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *hit = irb_block(&l->b), *miss = irb_block(&l->b), *step = irb_block(&l->b);
        IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
        Join j = {.ty = l->pointer};
        IrValue *zero = int_value(l, 8, 0);
        irb_br(&l->b, hdr, &zero, 1);
        irb_at(&l->b, hdr);
        irb_cond_br(&l->b, compare(l, "cmp_ult", idx, len), body, miss);
        irb_at(&l->b, miss);
        bring(l, &j, as_pointer(l, word_value(l, 0)));
        irb_at(&l->b, body);
        IrValue *p = offset_by(l, s, to(l, "truncOrBitCast", idx, l->word));
        irb_cond_br(&l->b, compare(l, "cmp_eq", load(l, p, l->ints[0]), c), hit, step);
        irb_at(&l->b, hit);
        bring(l, &j, p);
        irb_at(&l->b, step);
        IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
        irb_br(&l->b, hdr, &next, 1);
        return meet(l, &j);
    }
    if (sv_eq_cstr(nm, "memccpy")) {
        *matched = true;
        IrValue *dst = value(l, n->kids[0]), *src = value(l, n->kids[1]);
        IrValue *c = to(l, "trunc", value(l, n->kids[2]), l->ints[0]), *len = value(l, n->kids[3]);
        IrValue *obj = n->kid_count == 5 ? value(l, n->kids[4]) : NULL;
        if (!dst || !src || !c || !len || !l->b.block) return NULL;
        IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *hit = irb_block(&l->b), *miss = irb_block(&l->b), *step = irb_block(&l->b);
        IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
        Join j = {.ty = l->pointer};
        IrValue *zero = int_value(l, 8, 0);
        irb_br(&l->b, hdr, &zero, 1);
        irb_at(&l->b, hdr);
        irb_cond_br(&l->b, compare(l, "cmp_ult", idx, len), body, miss);
        irb_at(&l->b, miss);
        bring(l, &j, as_pointer(l, word_value(l, 0)));
        irb_at(&l->b, body);
        if (obj) trap_if(l, compare(l, "cmp_uge", idx, obj));
        IrValue *w = to(l, "truncOrBitCast", idx, l->word);
        IrValue *ch = load(l, offset_by(l, src, w), l->ints[0]);
        store(l, ch, offset_by(l, dst, w));
        IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
        irb_cond_br(&l->b, compare(l, "cmp_eq", ch, c), hit, step);
        irb_at(&l->b, hit);
        bring(l, &j, offset_by(l, dst, to(l, "truncOrBitCast", next, l->word)));
        irb_at(&l->b, step);
        irb_br(&l->b, hdr, &next, 1);
        return meet(l, &j);
    }
    if (sv_eq_cstr(nm, "strlen") || sv_eq_cstr(nm, "strnlen")) {
        *matched = true;
        IrValue *s = value(l, n->kids[0]);
        IrValue *lim = n->kid_count > 1 ? value(l, n->kids[1]) : NULL;
        return emit_strlen(l, s, lim);
    }
    if (sv_eq_cstr(nm, "strcmp") || sv_eq_cstr(nm, "strncmp") || sv_eq_cstr(nm, "strcasecmp") || sv_eq_cstr(nm, "strncasecmp")) {
        *matched = true;
        const bool fold = sv_eq_cstr(nm, "strcasecmp") || sv_eq_cstr(nm, "strncasecmp");
        IrValue *a = value(l, n->kids[0]), *b = value(l, n->kids[1]);
        IrValue *lim = n->kid_count > 2 ? value(l, n->kids[2]) : NULL;
        return emit_strcmp(l, a, b, lim, fold);
    }
    if (sv_eq_cstr(nm, "strcpy") || sv_eq_cstr(nm, "stpcpy")) {
        *matched = true;
        IrValue *dst = value(l, n->kids[0]), *src = value(l, n->kids[1]);
        IrValue *obj = n->kid_count == 3 ? value(l, n->kids[2]) : NULL;
        if (!dst || !src || !l->b.block) return dst;
        IrValue *len = emit_strlen(l, src, NULL);
        IrValue *need = op2(l, "add", len, int_value(l, 8, 1));
        if (obj) trap_if(l, compare(l, "cmp_ugt", need, obj));
        emit_memcpy_raw(l, dst, src, need);
        return sv_eq_cstr(nm, "stpcpy") ? offset_by(l, dst, to(l, "truncOrBitCast", len, l->word)) : dst;
    }
    if (sv_eq_cstr(nm, "strncpy") || sv_eq_cstr(nm, "stpncpy")) {
        *matched = true;
        IrValue *dst = value(l, n->kids[0]), *src = value(l, n->kids[1]), *lim = value(l, n->kids[2]);
        IrValue *obj = n->kid_count == 4 ? value(l, n->kids[3]) : NULL;
        if (!dst || !src || !lim || !l->b.block) return dst;
        if (obj) trap_if(l, compare(l, "cmp_ugt", lim, obj));
        IrValue *clen = emit_strlen(l, src, lim);
        emit_memcpy_raw(l, dst, src, clen);
        IrValue *end = offset_by(l, dst, to(l, "truncOrBitCast", clen, l->word));
        emit_memset(l, end, int_value(l, 1, 0), op2(l, "sub", lim, clen));
        return sv_eq_cstr(nm, "stpncpy") ? end : dst;
    }
    if (sv_eq_cstr(nm, "strcat") || sv_eq_cstr(nm, "strncat")) {
        *matched = true;
        const bool lim_mode = sv_eq_cstr(nm, "strncat");
        IrValue *dst = value(l, n->kids[0]), *src = value(l, n->kids[1]);
        IrValue *lim = lim_mode ? value(l, n->kids[2]) : NULL;
        IrValue *obj = n->kid_count == (lim_mode ? 4u : 3u) ? value(l, n->kids[n->kid_count - 1]) : NULL;
        if (!dst || !src || !l->b.block) return dst;
        IrValue *dlen = emit_strlen(l, dst, NULL);
        IrValue *slen = emit_strlen(l, src, lim);
        if (obj) {
            IrValue *bad1 = compare(l, "cmp_uge", dlen, obj);
            IrValue *bad2 = compare(l, "cmp_ugt", op2(l, "add", slen, int_value(l, 8, 1)), op2(l, "sub", obj, dlen));
            trap_if(l, op2(l, "or", bad1, bad2));
        }
        IrValue *end = offset_by(l, dst, to(l, "truncOrBitCast", dlen, l->word));
        emit_memcpy_raw(l, end, src, slen);
        store(l, int_value(l, 1, 0), offset_by(l, end, to(l, "truncOrBitCast", slen, l->word)));
        return dst;
    }
    if (sv_eq_cstr(nm, "strlcpy") || sv_eq_cstr(nm, "strlcat")) {
        *matched = true;
        const bool cat = sv_eq_cstr(nm, "strlcat");
        IrValue *dst = value(l, n->kids[0]), *src = value(l, n->kids[1]), *lim = value(l, n->kids[2]);
        IrValue *obj = n->kid_count == 4 ? value(l, n->kids[3]) : NULL;
        if (!dst || !src || !lim || !l->b.block) return NULL;
        if (obj) trap_if(l, compare(l, "cmp_ugt", lim, obj));
        IrValue *dlen = cat ? emit_strlen(l, dst, lim) : int_value(l, 8, 0);
        IrValue *slen = emit_strlen(l, src, NULL);
        IrBlock *do_cp = irb_block(&l->b), *done = irb_block(&l->b);
        irb_cond_br(&l->b, compare(l, "cmp_ult", dlen, lim), do_cp, done);
        irb_at(&l->b, do_cp);
        IrValue *rem = op2(l, "sub", op2(l, "sub", lim, dlen), int_value(l, 8, 1));
        IrValue *copy = chosen(l, compare(l, "cmp_ult", slen, rem), slen, rem);
        IrValue *at = offset_by(l, dst, to(l, "truncOrBitCast", dlen, l->word));
        emit_memcpy_raw(l, at, src, copy);
        store(l, int_value(l, 1, 0), offset_by(l, at, to(l, "truncOrBitCast", copy, l->word)));
        irb_br(&l->b, done, NULL, 0);
        irb_at(&l->b, done);
        return cat ? op2(l, "add", dlen, slen) : slen;
    }
    if (sv_eq_cstr(nm, "strchr") || sv_eq_cstr(nm, "strrchr")) {
        *matched = true;
        const bool rev = sv_eq_cstr(nm, "strrchr");
        IrValue *s = value(l, n->kids[0]), *c = to(l, "trunc", value(l, n->kids[1]), l->ints[0]);
        if (!s || !c || !l->b.block) return NULL;
        IrBlock *hdr = irb_block(&l->b), *step = irb_block(&l->b), *end = irb_block(&l->b);
        IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
        IrValue *best = rev ? irb_param(&l->b, hdr, l->pointer, false, IR_NONE) : NULL;
        Join j = {.ty = l->pointer};
        IrValue *init[2] = {int_value(l, 8, 0), as_pointer(l, word_value(l, 0))};
        irb_br(&l->b, hdr, init, rev ? 2 : 1);
        irb_at(&l->b, hdr);
        IrValue *p = offset_by(l, s, to(l, "truncOrBitCast", idx, l->word));
        IrValue *ch = load(l, p, l->ints[0]);
        if (!rev) {
            IrBlock *hit = irb_block(&l->b), *chk0 = irb_block(&l->b);
            irb_cond_br(&l->b, compare(l, "cmp_eq", ch, c), hit, chk0);
            irb_at(&l->b, hit);
            bring(l, &j, p);
            irb_at(&l->b, chk0);
            irb_cond_br(&l->b, compare(l, "cmp_eq", ch, int_value(l, 1, 0)), end, step);
            irb_at(&l->b, end);
            bring(l, &j, as_pointer(l, word_value(l, 0)));
            irb_at(&l->b, step);
            IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
            irb_br(&l->b, hdr, &next, 1);
        } else {
            IrValue *nbest = choose_val(l, compare(l, "cmp_eq", ch, c), p, best);
            irb_cond_br(&l->b, compare(l, "cmp_eq", ch, int_value(l, 1, 0)), end, step);
            irb_at(&l->b, end);
            bring(l, &j, nbest);
            irb_at(&l->b, step);
            IrValue *nxt[2] = {op2(l, "add", idx, int_value(l, 8, 1)), nbest};
            irb_br(&l->b, hdr, nxt, 2);
        }
        return meet(l, &j);
    }
    if (sv_eq_cstr(nm, "strstr")) {
        *matched = true;
        IrValue *hay = value(l, n->kids[0]), *ndl = value(l, n->kids[1]);
        if (!hay || !ndl || !l->b.block) return NULL;
        IrValue *nlen = emit_strlen(l, ndl, NULL);
        Join j = {.ty = l->pointer};
        IrBlock *empty = irb_block(&l->b), *pre = irb_block(&l->b), *hdr = irb_block(&l->b);
        IrBlock *miss = irb_block(&l->b), *cmp_pre = irb_block(&l->b), *cmp_hdr = irb_block(&l->b);
        IrBlock *cmp_body = irb_block(&l->b), *cmp_step = irb_block(&l->b), *hit = irb_block(&l->b), *step = irb_block(&l->b);
        IrValue *zero = int_value(l, 8, 0);
        irb_cond_br(&l->b, compare(l, "cmp_eq", nlen, zero), empty, pre);
        irb_at(&l->b, empty);
        bring(l, &j, hay);
        irb_at(&l->b, pre);
        irb_br(&l->b, hdr, &zero, 1);
        irb_at(&l->b, hdr);
        IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
        IrValue *p = offset_by(l, hay, to(l, "truncOrBitCast", idx, l->word));
        IrValue *ch = load(l, p, l->ints[0]);
        irb_cond_br(&l->b, compare(l, "cmp_eq", ch, int_value(l, 1, 0)), miss, cmp_pre);
        irb_at(&l->b, miss);
        bring(l, &j, as_pointer(l, word_value(l, 0)));
        irb_at(&l->b, cmp_pre);
        irb_br(&l->b, cmp_hdr, &zero, 1);
        irb_at(&l->b, cmp_hdr);
        IrValue *k = irb_param(&l->b, cmp_hdr, l->ints[3], false, IR_NONE);
        irb_cond_br(&l->b, compare(l, "cmp_eq", k, nlen), hit, cmp_body);
        irb_at(&l->b, hit);
        bring(l, &j, p);
        irb_at(&l->b, cmp_body);
        IrValue *kw = to(l, "truncOrBitCast", k, l->word);
        IrValue *hc = load(l, offset_by(l, p, kw), l->ints[0]);
        IrValue *nc = load(l, offset_by(l, ndl, kw), l->ints[0]);
        irb_cond_br(&l->b, compare(l, "cmp_eq", hc, nc), cmp_step, step);
        irb_at(&l->b, cmp_step);
        IrValue *kn = op2(l, "add", k, int_value(l, 8, 1));
        irb_br(&l->b, cmp_hdr, &kn, 1);
        irb_at(&l->b, step);
        IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
        irb_br(&l->b, hdr, &next, 1);
        return meet(l, &j);
    }
    if (sv_eq_cstr(nm, "strpbrk") || sv_eq_cstr(nm, "strspn") || sv_eq_cstr(nm, "strcspn")) {
        *matched = true;
        const bool pbrk = sv_eq_cstr(nm, "strpbrk"), spn = sv_eq_cstr(nm, "strspn");
        IrValue *s = value(l, n->kids[0]), *set = value(l, n->kids[1]);
        if (!s || !set || !l->b.block) return NULL;
        IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *stop = irb_block(&l->b), *nul = irb_block(&l->b), *step = irb_block(&l->b);
        IrValue *idx = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
        Join j = {.ty = pbrk ? l->pointer : l->ints[3]};
        IrValue *zero = int_value(l, 8, 0);
        irb_br(&l->b, hdr, &zero, 1);
        irb_at(&l->b, hdr);
        IrValue *p = offset_by(l, s, to(l, "truncOrBitCast", idx, l->word));
        IrValue *ch = load(l, p, l->ints[0]);
        irb_cond_br(&l->b, compare(l, "cmp_eq", ch, int_value(l, 1, 0)), nul, body);
        irb_at(&l->b, nul);
        bring(l, &j, pbrk ? as_pointer(l, word_value(l, 0)) : idx);
        irb_at(&l->b, body);
        IrValue *in = emit_in_set(l, set, ch);
        irb_cond_br(&l->b, spn ? in : op2(l, "xor", in, irb_int(&l->b, l->bit, 1)), step, stop);
        irb_at(&l->b, stop);
        bring(l, &j, pbrk ? p : idx);
        irb_at(&l->b, step);
        IrValue *next = op2(l, "add", idx, int_value(l, 8, 1));
        irb_br(&l->b, hdr, &next, 1);
        return meet(l, &j);
    }
    return NULL;
}

static IrValue *overflow_builtin(Low *l, const CbNode *n, bool *matched) {
    const StrView nm = n->text;
    const bool pred = sv_eq_cstr(nm, "add_overflow_p") || sv_eq_cstr(nm, "sub_overflow_p") || sv_eq_cstr(nm, "mul_overflow_p");
    const bool gen = sv_eq_cstr(nm, "add_overflow") || sv_eq_cstr(nm, "sub_overflow") || sv_eq_cstr(nm, "mul_overflow");
    if (pred || gen) {
        *matched = true;
        const CbType *at = n->kids[0]->type, *bt = n->kids[1]->type;
        const CbType *rt = pred ? n->calc : n->kids[2]->type->of;
        IrValue *av = value(l, n->kids[0]), *bv = value(l, n->kids[1]);
        IrValue *dst = pred ? NULL : value(l, n->kids[2]);
        if (!av || !bv || (!pred && !dst)) return NULL;
        IrValue *res_val = NULL, *ov = NULL;
        const bool same = at->kind == CB_T_INT && bt->kind == CB_T_INT && rt->kind == CB_T_INT &&
                          at->size == bt->size && at->size == rt->size &&
                          at->is_signed == bt->is_signed && at->is_signed == rt->is_signed;
        if (same) {
            const char *op = nm.ptr[0] == 'a' ? (at->is_signed ? "sadd" : "uadd")
                           : nm.ptr[0] == 's' ? (at->is_signed ? "ssub" : "usub")
                                              : (at->is_signed ? "smul" : "umul");
            res_val = with_overflow(l, op, av, bv, &ov);
        } else {
            IrValue *a64 = resized(l, av, at, 8), *b64 = resized(l, bv, bt, 8);
            IrValue *z64 = int_value(l, 8, 0), *m1 = int_value(l, 8, UINT64_MAX);
            IrValue *a_neg = at->is_signed ? compare(l, "cmp_slt", a64, z64) : irb_int(&l->b, l->bit, 0);
            IrValue *b_neg = bt->is_signed ? compare(l, "cmp_slt", b64, z64) : irb_int(&l->b, l->bit, 0);
            IrValue *lo = NULL;
            if (nm.ptr[0] == 'a' || nm.ptr[0] == 's') {
                IrValue *a_hi = chosen(l, a_neg, m1, z64), *b_hi = chosen(l, b_neg, m1, z64);
                IrValue *cb = NULL, *hi = NULL;
                if (nm.ptr[0] == 'a') {
                    lo = with_overflow(l, "uadd", a64, b64, &cb);
                    hi = op2(l, "add", op2(l, "add", a_hi, b_hi), to(l, "zext", cb, l->ints[3]));
                } else {
                    lo = with_overflow(l, "usub", a64, b64, &cb);
                    hi = op2(l, "sub", op2(l, "sub", a_hi, b_hi), to(l, "zext", cb, l->ints[3]));
                }
                if (rt->kind == CB_T_BOOL) {
                    IrValue *ok_lo = compare(l, "cmp_ule", lo, int_value(l, 8, 1));
                    IrValue *ok_hi = compare(l, "cmp_eq", hi, z64);
                    ov = op2(l, "xor", op2(l, "and", ok_lo, ok_hi), irb_int(&l->b, l->bit, 1));
                    res_val = op2(l, "and", to(l, "trunc", lo, l->ints[0]), int_value(l, 1, 1));
                } else if (!rt->is_signed) {
                    IrValue *trunc_v = rt->size < 8 ? to(l, "trunc", lo, int_ty(l, rt->size)) : lo;
                    IrValue *ext_v = rt->size < 8 ? to(l, "zext", trunc_v, l->ints[3]) : lo;
                    IrValue *fits = op2(l, "and", compare(l, "cmp_eq", hi, z64), compare(l, "cmp_eq", ext_v, lo));
                    ov = op2(l, "xor", fits, irb_int(&l->b, l->bit, 1));
                    res_val = trunc_v;
                } else {
                    IrValue *trunc_v = rt->size < 8 ? to(l, "trunc", lo, int_ty(l, rt->size)) : lo;
                    IrValue *ext_v = rt->size < 8 ? to(l, "sext", trunc_v, l->ints[3]) : lo;
                    IrValue *ext_hi = op2(l, "ashr", ext_v, int_value(l, 8, 63));
                    IrValue *fits = op2(l, "and", compare(l, "cmp_eq", hi, ext_hi), compare(l, "cmp_eq", ext_v, lo));
                    ov = op2(l, "xor", fits, irb_int(&l->b, l->bit, 1));
                    res_val = trunc_v;
                }
            } else {
                IrValue *a_abs = chosen(l, a_neg, op2(l, "sub", z64, a64), a64);
                IrValue *b_abs = chosen(l, b_neg, op2(l, "sub", z64, b64), b64);
                IrValue *p_ov = NULL;
                IrValue *p_lo = with_overflow(l, "umul", a_abs, b_abs, &p_ov);
                IrValue *r_neg = op2(l, "xor", a_neg, b_neg);
                lo = chosen(l, r_neg, op2(l, "sub", z64, p_lo), p_lo);
                IrValue *is_zero = compare(l, "cmp_eq", p_lo, z64);
                IrValue *non_zero = op2(l, "xor", is_zero, irb_int(&l->b, l->bit, 1));
                IrValue *fits_mag = NULL;
                if (rt->kind == CB_T_BOOL) {
                    fits_mag = op2(l, "and", op2(l, "xor", r_neg, irb_int(&l->b, l->bit, 1)), compare(l, "cmp_ule", p_lo, int_value(l, 8, 1)));
                    res_val = op2(l, "and", to(l, "trunc", lo, l->ints[0]), int_value(l, 1, 1));
                } else if (!rt->is_signed) {
                    const uint64_t umax = rt->size == 8 ? UINT64_MAX : (UINT64_C(1) << (rt->size * 8)) - 1;
                    fits_mag = op2(l, "and", op2(l, "xor", r_neg, irb_int(&l->b, l->bit, 1)), compare(l, "cmp_ule", p_lo, int_value(l, 8, umax)));
                    res_val = rt->size < 8 ? to(l, "trunc", lo, int_ty(l, rt->size)) : lo;
                } else {
                    const uint64_t smin_mag = UINT64_C(1) << (rt->size * 8 - 1);
                    IrValue *lim = chosen(l, r_neg, int_value(l, 8, smin_mag), int_value(l, 8, smin_mag - 1));
                    fits_mag = compare(l, "cmp_ule", p_lo, lim);
                    res_val = rt->size < 8 ? to(l, "trunc", lo, int_ty(l, rt->size)) : lo;
                }
                IrValue *fits = op2(l, "and", op2(l, "xor", p_ov, irb_int(&l->b, l->bit, 1)), op2(l, "or", is_zero, op2(l, "and", non_zero, fits_mag)));
                ov = op2(l, "xor", fits, irb_int(&l->b, l->bit, 1));
            }
        }
        if (!pred) store(l, res_val, dst);
        return to(l, "zext", ov, l->ints[0]);
    }
    if (sv_eq_cstr(nm, "addc") || sv_eq_cstr(nm, "subc")) {
        *matched = true;
        const bool is_sub = sv_eq_cstr(nm, "subc");
        IrValue *x = value(l, n->kids[0]), *y = value(l, n->kids[1]), *cin = value(l, n->kids[2]), *cout_p = value(l, n->kids[3]);
        if (!x || !y || !cin || !cout_p) return NULL;
        IrValue *c1 = NULL, *c2 = NULL;
        IrValue *s1 = with_overflow(l, is_sub ? "usub" : "uadd", x, y, &c1);
        IrValue *s2 = with_overflow(l, is_sub ? "usub" : "uadd", s1, cin, &c2);
        IrValue *co = to(l, "zext", op2(l, "or", c1, c2), x->ty);
        store(l, co, cout_p);
        return s2;
    }
    return NULL;
}

static IrValue *libm_builtin_lower(Low *l, const CbNode *n, bool *matched) {
    const StrView nm = n->text;
    if (sv_starts_with_cstr(nm, "sincos")) {
        *matched = true;
        IrValue *x = value(l, n->kids[0]), *sp = value(l, n->kids[1]), *cp = value(l, n->kids[2]);
        if (!x || !sp || !cp) return NULL;
        store(l, op1(l, "int_sin", x), sp);
        store(l, op1(l, "int_cos", x), cp);
        return NULL;
    }
    static const char *const stems[] = {
        "acos", "acosh", "asin", "asinh", "atan", "atan2", "atanh", "cbrt", "cosh", "erf", "erfc", "exp10",
        "expm1", "frexp", "hypot", "ilogb", "ldexp", "lgamma", "log1p", "logb", "modf", "nextafter", "nexttoward",
        "pow", "remainder", "remquo", "scalbln", "scalbn", "sinh", "tan", "tanh", "tgamma",
    };
    for (size_t i = 0; i < sizeof stems / sizeof *stems; i++) {
        const size_t sl = strlen(stems[i]);
        if (nm.len < sl || memcmp(nm.ptr, stems[i], sl) != 0) continue;
        if (nm.len != sl && !(nm.len == sl + 1 && (nm.ptr[sl] == 'f' || nm.ptr[sl] == 'l'))) continue;
        *matched = true;
        const bool is_f = nm.len == sl + 1 && nm.ptr[sl] == 'f';
        const char *sym = strcmp(stems[i], "exp10") == 0 ? (is_f ? "__exp10f" : "__exp10")
                        : is_f ? one_printf(l->cx->arena, "%sf", stems[i]) : stems[i];
        const CbType *ts[3] = {0};
        IrValue *vs[3] = {0};
        for (uint32_t k = 0; k < n->kid_count; k++) {
            ts[k] = n->kids[k]->type;
            if (!(vs[k] = value(l, n->kids[k]))) return NULL;
        }
        return call_c_extern(l, sym, n->type, ts, vs, n->kid_count);
    }
    return NULL;
}

static IrValue *fp_extra_builtin(Low *l, const CbNode *n, bool *matched) {
    const StrView nm = n->text;
    if (sv_eq_cstr(nm, "flt_rounds")) {
        *matched = true;
        IrValue *r = call_c_extern(l, "fegetround", cb_basic(CB_INT32), NULL, NULL, 0);
        if (!r) return NULL;
        return op2(l, "and", op2(l, "add", op2(l, "lshr", r, int_value(l, 4, 22)), int_value(l, 4, 1)), int_value(l, 4, 3));
    }
    if (sv_starts_with_cstr(nm, "canonicalize")) {
        *matched = true;
        IrValue *v = value(l, n->kids[0]);
        return op2(l, "int_minnum", v, v);
    }
    if (sv_starts_with_cstr(nm, "fmaximum_num") || sv_starts_with_cstr(nm, "fminimum_num")) {
        *matched = true;
        IrValue *a = value(l, n->kids[0]), *b = value(l, n->kids[1]);
        a = op2(l, "int_minnum", a, a);
        b = op2(l, "int_minnum", b, b);
        return op2(l, sv_starts_with_cstr(nm, "fmaximum_num") ? "int_maxnum" : "int_minnum", a, b);
    }
    if (sv_eq_cstr(nm, "is_aligned") || sv_eq_cstr(nm, "align_up") || sv_eq_cstr(nm, "align_down")) {
        *matched = true;
        const CbType *t = n->kids[0]->type;
        IrValue *v = value(l, n->kids[0]), *al = value(l, n->kids[1]);
        if (!v || !al) return NULL;
        const bool ptr = t->kind == CB_T_POINTER;
        if (sv_eq_cstr(nm, "is_aligned")) {
            IrValue *w = ptr ? to(l, "sextOrBitCast", as_word(l, v), l->ints[3]) : resized(l, v, t, 8);
            IrValue *m = op2(l, "sub", al, int_value(l, 8, 1));
            return to(l, "zext", compare(l, "cmp_eq", op2(l, "and", w, m), int_value(l, 8, 0)), l->ints[0]);
        }
        const uint64_t sz = ptr ? 8 : t->size;
        IrValue *w = ptr ? to(l, "sextOrBitCast", as_word(l, v), l->ints[3]) : v;
        IrValue *a = sz < 8 ? to(l, "trunc", al, int_ty(l, sz)) : al;
        IrValue *m = op2(l, "sub", a, int_value(l, sz, 1));
        IrValue *base = sv_eq_cstr(nm, "align_up") ? op2(l, "add", w, m) : w;
        IrValue *r = op2(l, "and", base, op2(l, "xor", m, int_value(l, sz, UINT64_MAX)));
        return ptr ? as_pointer(l, to(l, "truncOrBitCast", r, l->word)) : r;
    }
    if (sv_eq_cstr(nm, "isnan") || sv_eq_cstr(nm, "isinf") || sv_eq_cstr(nm, "isinf_sign") ||
        sv_eq_cstr(nm, "isfinite") || sv_eq_cstr(nm, "isnormal") || sv_starts_with_cstr(nm, "signbit") ||
        sv_eq_cstr(nm, "iszero") || sv_eq_cstr(nm, "issubnormal") || sv_eq_cstr(nm, "issignaling")) {
        *matched = true;
        IrValue *v = value(l, n->kids[0]);
        if (!v) return NULL;
        const uint64_t sz = n->kids[0]->type->size;
        if (sv_starts_with_cstr(nm, "signbit")) {
            store(l, v, scratch(l));
            IrValue *bits = load(l, scratch(l), int_ty(l, sz));
            IrValue *s = op2(l, "lshr", bits, int_value(l, sz, sz * 8 - 1));
            return sz == 8 ? to(l, "trunc", s, l->ints[2]) : s;
        }
        if (sv_eq_cstr(nm, "issignaling")) {
            store(l, v, scratch(l));
            IrValue *bits = load(l, scratch(l), int_ty(l, sz));
            IrValue *ab = op2(l, "and", bits, int_value(l, sz, sz == 4 ? 0x7fffffffu : UINT64_C(0x7fffffffffffffff)));
            IrValue *gt = compare(l, "cmp_ugt", ab, int_value(l, sz, sz == 4 ? 0x7f800000u : UINT64_C(0x7ff0000000000000)));
            IrValue *lt = compare(l, "cmp_ult", ab, int_value(l, sz, sz == 4 ? 0x7fc00000u : UINT64_C(0x7ff8000000000000)));
            return to(l, "zext", op2(l, "and", gt, lt), l->ints[2]);
        }
        if (sv_eq_cstr(nm, "isnan")) return to(l, "zext", compare(l, "fcmp_uno", v, v), l->ints[2]);
        if (sv_eq_cstr(nm, "iszero")) return to(l, "zext", compare(l, "fcmp_oeq", v, fp_const(l, v->ty, sz, 0.0)), l->ints[2]);
        IrValue *ax = op1(l, "int_fabs", v);
        IrValue *inf = fp_const(l, v->ty, sz, (double)INFINITY);
        if (sv_eq_cstr(nm, "isfinite")) return to(l, "zext", compare(l, "fcmp_olt", ax, inf), l->ints[2]);
        if (sv_eq_cstr(nm, "isinf")) return to(l, "zext", compare(l, "fcmp_oeq", ax, inf), l->ints[2]);
        if (sv_eq_cstr(nm, "isinf_sign")) {
            IrValue *pos = compare(l, "fcmp_oeq", v, inf);
            IrValue *neg = compare(l, "fcmp_oeq", v, fp_const(l, v->ty, sz, -(double)INFINITY));
            return chosen(l, pos, int_value(l, 4, 1), chosen(l, neg, int_value(l, 4, UINT64_MAX), int_value(l, 4, 0)));
        }
        IrValue *min_n = fp_const(l, v->ty, sz, sz == 4 ? (double)1.1754943508222875e-38f : 2.2250738585072014e-308);
        if (sv_eq_cstr(nm, "issubnormal"))
            return to(l, "zext", op2(l, "and", compare(l, "fcmp_ogt", ax, fp_const(l, v->ty, sz, 0.0)),
                                               compare(l, "fcmp_olt", ax, min_n)), l->ints[2]);
        return to(l, "zext", op2(l, "and", compare(l, "fcmp_oge", ax, min_n), compare(l, "fcmp_olt", ax, inf)), l->ints[2]);
    }
    if (sv_eq_cstr(nm, "isfpclass")) {
        *matched = true;
        IrValue *v = value(l, n->kids[0]), *mask = value(l, n->kids[1]);
        if (!v || !mask) return NULL;
        const uint64_t sz = n->kids[0]->type->size;
        store(l, v, scratch(l));
        IrValue *bits = load(l, scratch(l), int_ty(l, sz));
        IrValue *neg = compare(l, "cmp_slt", bits, int_value(l, sz, 0));
        IrValue *ab = op2(l, "and", bits, int_value(l, sz, sz == 4 ? 0x7fffffffu : UINT64_C(0x7fffffffffffffff)));
        IrValue *exp_m = int_value(l, sz, sz == 4 ? 0x7f800000u : UINT64_C(0x7ff0000000000000));
        IrValue *qnan_m = int_value(l, sz, sz == 4 ? 0x7fc00000u : UINT64_C(0x7ff8000000000000));
        IrValue *min_m = int_value(l, sz, sz == 4 ? 0x00800000u : UINT64_C(0x0010000000000000));
        IrValue *zero_m = int_value(l, sz, 0);
        IrValue *cls = chosen(l, neg, int_value(l, 4, 0x008), int_value(l, 4, 0x100));          /* normal */
        cls = chosen(l, compare(l, "cmp_ult", ab, min_m), chosen(l, neg, int_value(l, 4, 0x010), int_value(l, 4, 0x080)), cls);
        cls = chosen(l, compare(l, "cmp_eq", ab, zero_m), chosen(l, neg, int_value(l, 4, 0x020), int_value(l, 4, 0x040)), cls);
        cls = chosen(l, compare(l, "cmp_eq", ab, exp_m), chosen(l, neg, int_value(l, 4, 0x004), int_value(l, 4, 0x200)), cls);
        cls = chosen(l, compare(l, "cmp_ugt", ab, exp_m), int_value(l, 4, 0x001), cls);         /* sNaN */
        cls = chosen(l, compare(l, "cmp_uge", ab, qnan_m), int_value(l, 4, 0x002), cls);        /* qNaN */
        return to(l, "zext", compare(l, "cmp_ne", op2(l, "and", cls, mask), int_value(l, 4, 0)), l->ints[2]);
    }
    if (sv_eq_cstr(nm, "fpclassify")) {
        *matched = true;
        IrValue *c[5];
        for (int i = 0; i < 5; i++) if (!(c[i] = value(l, n->kids[i]))) return NULL;
        IrValue *v = value(l, n->kids[5]);
        if (!v) return NULL;
        const uint64_t sz = n->kids[5]->type->size;
        IrValue *ax = op1(l, "int_fabs", v);
        IrValue *inf = fp_const(l, v->ty, sz, (double)INFINITY);
        IrValue *zero = fp_const(l, v->ty, sz, 0.0);
        IrValue *min_n = fp_const(l, v->ty, sz, sz == 4 ? (double)1.1754943508222875e-38f : 2.2250738585072014e-308);
        IrValue *r = chosen(l, compare(l, "fcmp_olt", ax, min_n), c[3], c[2]);
        r = chosen(l, compare(l, "fcmp_oeq", v, zero), c[4], r);
        r = chosen(l, compare(l, "fcmp_oeq", ax, inf), c[1], r);
        return chosen(l, compare(l, "fcmp_uno", v, v), c[0], r);
    }
    static const struct { const char *name, *pred; } rels[] = {
        {"isgreater", "fcmp_ogt"}, {"isgreaterequal", "fcmp_oge"}, {"isless", "fcmp_olt"},
        {"islessequal", "fcmp_ole"}, {"islessgreater", "fcmp_one"}, {"isunordered", "fcmp_uno"},
    };
    for (size_t i = 0; i < sizeof rels / sizeof *rels; i++) {
        if (!sv_eq_cstr(nm, rels[i].name)) continue;
        *matched = true;
        IrValue *a = value(l, n->kids[0]), *b = value(l, n->kids[1]);
        return to(l, "zext", compare(l, rels[i].pred, a, b), l->ints[2]);
    }
    if (sv_eq_cstr(nm, "arm_jcvt")) {
        *matched = true;
        IrValue *v = value(l, n->kids[0]);
        if (!v) return NULL;
        store(l, v, scratch(l));
        IrValue *bits = load(l, scratch(l), l->ints[3]);
        IrValue *sign = op2(l, "lshr", bits, int_value(l, 8, 63));
        IrValue *exp = op2(l, "and", op2(l, "lshr", bits, int_value(l, 8, 52)), int_value(l, 8, 0x7ff));
        IrValue *mant = op2(l, "and", bits, int_value(l, 8, UINT64_C(0x000fffffffffffff)));
        IrValue *sig = op2(l, "or", mant, int_value(l, 8, UINT64_C(1) << 52));
        IrValue *in_range = op2(l, "and", compare(l, "cmp_uge", exp, int_value(l, 8, 1023)),
                                          compare(l, "cmp_ult", exp, int_value(l, 8, 1107)));
        IrValue *right_shift = compare(l, "cmp_ult", exp, int_value(l, 8, 1075));
        IrValue *rsh = op2(l, "sub", int_value(l, 8, 1075), exp);
        IrValue *lsh = op2(l, "sub", exp, int_value(l, 8, 1075));
        IrValue *mag64 = chosen(l, right_shift, op2(l, "lshr", sig, rsh), op2(l, "shl", sig, lsh));
        IrValue *mag32 = to(l, "trunc", mag64, l->ints[2]);
        IrValue *signed32 = chosen(l, compare(l, "cmp_ne", sign, int_value(l, 8, 0)), op2(l, "sub", int_value(l, 4, 0), mag32), mag32);
        return chosen(l, in_range, signed32, int_value(l, 4, 0));
    }
    if (sv_eq_cstr(nm, "powi")) {
        *matched = true;
        IrValue *base = value(l, n->kids[0]), *exp_i = value(l, n->kids[1]);
        if (!base || !exp_i || !l->b.block) return NULL;
        const uint64_t sz = n->type->size;
        IrValue *one = fp_const(l, base->ty, sz, 1.0);
        IrValue *neg = compare(l, "cmp_slt", exp_i, int_value(l, 4, 0));
        IrValue *e64 = to(l, "sext", exp_i, l->ints[3]);
        IrValue *mag = chosen(l, neg, op2(l, "sub", int_value(l, 8, 0), e64), e64);
        IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *done = irb_block(&l->b);
        IrValue *init[3] = {one, base, mag};
        irb_br(&l->b, hdr, init, 3);
        irb_at(&l->b, hdr);
        IrValue *acc = irb_param(&l->b, hdr, base->ty, false, IR_NONE);
        IrValue *cur = irb_param(&l->b, hdr, base->ty, false, IR_NONE);
        IrValue *rem = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
        irb_cond_br(&l->b, compare(l, "cmp_ne", rem, int_value(l, 8, 0)), body, done);
        irb_at(&l->b, body);
        IrValue *odd = compare(l, "cmp_ne", op2(l, "and", rem, int_value(l, 8, 1)), int_value(l, 8, 0));
        IrValue *nacc = choose_val(l, odd, op2(l, "fmul", acc, cur), acc);
        IrValue *ncur = op2(l, "fmul", cur, cur);
        IrValue *nrem = op2(l, "lshr", rem, int_value(l, 8, 1));
        IrValue *nxt[3] = {nacc, ncur, nrem};
        irb_br(&l->b, hdr, nxt, 3);
        irb_at(&l->b, done);
        return choose_val(l, neg, op2(l, "fdiv", one, acc), acc);
    }
    if (sv_starts_with_cstr(nm, "arm_crc32")) {
        *matched = true;
        IrValue *crc = value(l, n->kids[0]), *val = value(l, n->kids[1]);
        if (!crc || !val || !l->b.block) return NULL;
        const bool castagnoli = nm.ptr[9] == 'c';
        const uint32_t poly = castagnoli ? 0x82F63B78u : 0xEDB88320u;
        const uint64_t vsz = n->kids[1]->type->size;
        const uint32_t bits = (uint32_t)(vsz * 8);
        IrValue *v64 = vsz < 8 ? to(l, "zext", val, l->ints[3]) : val;
        IrBlock *hdr = irb_block(&l->b), *body = irb_block(&l->b), *done = irb_block(&l->b);
        IrValue *init[3] = {crc, v64, int_value(l, 4, bits)};
        irb_br(&l->b, hdr, init, 3);
        irb_at(&l->b, hdr);
        IrValue *c = irb_param(&l->b, hdr, l->ints[2], false, IR_NONE);
        IrValue *d = irb_param(&l->b, hdr, l->ints[3], false, IR_NONE);
        IrValue *rem = irb_param(&l->b, hdr, l->ints[2], false, IR_NONE);
        irb_cond_br(&l->b, compare(l, "cmp_ne", rem, int_value(l, 4, 0)), body, done);
        irb_at(&l->b, body);
        IrValue *bit = op2(l, "and", op2(l, "xor", c, to(l, "trunc", d, l->ints[2])), int_value(l, 4, 1));
        IrValue *mask = op2(l, "sub", int_value(l, 4, 0), bit);
        IrValue *nc = op2(l, "xor", op2(l, "lshr", c, int_value(l, 4, 1)), op2(l, "and", mask, int_value(l, 4, poly)));
        IrValue *nd = op2(l, "lshr", d, int_value(l, 8, 1));
        IrValue *nr = op2(l, "sub", rem, int_value(l, 4, 1));
        IrValue *nxt[3] = {nc, nd, nr};
        irb_br(&l->b, hdr, nxt, 3);
        irb_at(&l->b, done);
        return c;
    }
    if (sv_starts_with_cstr(nm, "stdc_")) {
        *matched = true;
        const StrView op = sv_make(nm.ptr + 5, nm.len - 5);
        IrValue *v = value(l, n->kids[0]);
        if (!v) return NULL;
        const uint64_t sz = n->kids[0]->type->size, w = sz * 8;
        if (sv_eq_cstr(op, "rotate_left") || sv_eq_cstr(op, "rotate_right")) {
            const bool left = sv_eq_cstr(op, "rotate_left");
            IrValue *amt = value(l, n->kids[1]);
            if (!amt) return NULL;
            const uint64_t csz = sz < 4 ? 4 : sz;
            IrValue *x = sz < 4 ? to(l, "zext", v, l->ints[2]) : v;
            IrValue *a = csz == 8 ? to(l, "zext", amt, l->ints[3]) : amt;
            IrValue *s = op2(l, "and", a, int_value(l, csz, w - 1));
            IrValue *inv = op2(l, "and", op2(l, "sub", int_value(l, csz, 0), s), int_value(l, csz, w - 1));
            IrValue *rot = op2(l, "or", op2(l, left ? "shl" : "lshr", x, s), op2(l, left ? "lshr" : "shl", x, inv));
            return sz < 4 ? to(l, "trunc", rot, int_ty(l, sz)) : rot;
        }
        IrValue *zero = int_value(l, sz, 0), *ones = int_value(l, sz, UINT64_MAX);
        IrValue *inv_v = op2(l, "xor", v, ones);
        if (sv_eq_cstr(op, "has_single_bit")) {
            IrValue *pc = op1(l, "int_ctpop", v);
            return to(l, "zext", compare(l, "cmp_eq", pc, int_value(l, sz, 1)), l->ints[0]);
        }
        if (sv_eq_cstr(op, "bit_floor")) {
            IrValue *lz = op2(l, "int_ctlz", v, irb_int(&l->b, l->bit, 0));
            IrValue *shift = op2(l, "sub", int_value(l, sz, w - 1), lz);
            IrValue *res = op2(l, "shl", int_value(l, sz, 1), shift);
            return chosen(l, compare(l, "cmp_eq", v, zero), zero, res);
        }
        if (sv_eq_cstr(op, "bit_ceil")) {
            IrValue *vm1 = op2(l, "sub", v, int_value(l, sz, 1));
            IrValue *lz = op2(l, "int_ctlz", vm1, irb_int(&l->b, l->bit, 0));
            IrValue *bw = op2(l, "sub", int_value(l, sz, w), lz);
            IrValue *le1 = compare(l, "cmp_ule", v, int_value(l, sz, 1));
            IrValue *ov = compare(l, "cmp_uge", bw, int_value(l, sz, w));
            return chosen(l, le1, int_value(l, sz, 1), chosen(l, ov, zero, op2(l, "shl", int_value(l, sz, 1), bw)));
        }
        IrValue *raw = NULL;
        if (sv_eq_cstr(op, "leading_zeros")) raw = op2(l, "int_ctlz", v, irb_int(&l->b, l->bit, 0));
        else if (sv_eq_cstr(op, "leading_ones")) raw = op2(l, "int_ctlz", inv_v, irb_int(&l->b, l->bit, 0));
        else if (sv_eq_cstr(op, "trailing_zeros")) raw = op2(l, "int_cttz", v, irb_int(&l->b, l->bit, 0));
        else if (sv_eq_cstr(op, "trailing_ones")) raw = op2(l, "int_cttz", inv_v, irb_int(&l->b, l->bit, 0));
        else if (sv_eq_cstr(op, "count_ones")) raw = op1(l, "int_ctpop", v);
        else if (sv_eq_cstr(op, "count_zeros")) raw = op1(l, "int_ctpop", inv_v);
        else if (sv_eq_cstr(op, "bit_width"))
            raw = op2(l, "sub", int_value(l, sz, w), op2(l, "int_ctlz", v, irb_int(&l->b, l->bit, 0)));
        else {
            const bool lead = sv_starts_with_cstr(op, "first_leading");
            const bool find_one = op.ptr[op.len - 1] == 'e';
            IrValue *target = find_one ? v : inv_v;
            IrValue *cnt = op2(l, lead ? "int_ctlz" : "int_cttz", target, irb_int(&l->b, l->bit, 0));
            raw = chosen(l, compare(l, "cmp_eq", target, zero), zero, op2(l, "add", cnt, int_value(l, sz, 1)));
        }
        return sz < 4 ? to(l, "zext", raw, l->ints[2]) : sz > 4 ? to(l, "trunc", raw, l->ints[2]) : raw;
    }
    if (sv_starts_with_cstr(nm, "arm_rint32") || sv_starts_with_cstr(nm, "arm_rint64")) {
        *matched = true;
        IrValue *v = value(l, n->kids[0]);
        if (!v) return NULL;
        const uint64_t sz = n->kids[0]->type->size;
        const bool is64 = sv_starts_with_cstr(nm, "arm_rint64");
        const bool trunc_mode = nm.ptr[10] == 'z';
        IrValue *rounded = op1(l, trunc_mode ? "int_trunc" : "int_rint", v);
        const double lo = is64 ? -9223372036854775808.0 : -2147483648.0;
        const double hi = is64 ? 9223372036854775808.0 : 2147483648.0;
        IrValue *ok = op2(l, "and", compare(l, "fcmp_oge", rounded, fp_const(l, v->ty, sz, lo)),
                                    compare(l, "fcmp_olt", rounded, fp_const(l, v->ty, sz, hi)));
        return choose_val(l, ok, rounded, fp_const(l, v->ty, sz, lo));
    }
    return NULL;
}

static IrValue *known_function(Low *l, const CbNode *n) {
    if (sv_eq_cstr(n->text, "yield_hint")) {
        irb_builtin(&l->b, "inline: yield", NULL, NULL, NULL, 0);
        return NULL;
    }
    bool matched = false;
    IrValue *r = c11_atomic_builtin_lower(l, n, &matched);
    if (matched) return r;
    r = memory_string_builtin(l, n, &matched);
    if (matched) return r;
    r = overflow_builtin(l, n, &matched);
    if (matched) return r;
    r = fp_extra_builtin(l, n, &matched);
    if (matched) return r;
    r = libm_builtin_lower(l, n, &matched);
    if (matched) return r;
    if (sv_eq_cstr(n->text, "trap") || sv_eq_cstr(n->text, "unreachable")) {
        if (sv_eq_cstr(n->text, "trap")) irb_builtin(&l->b, "int_trap", NULL, NULL, NULL, 0);
        irb_unreachable(&l->b);
        irb_at(&l->b, NULL);
        return NULL;
    }
    if (sv_eq_cstr(n->text, "vaddv") || sv_starts_with_cstr(n->text, "reduce_")) {
        const CbType *of = n->kids[0]->type->of;
        IrValue **v = new_lanes(l, n->kids[0]);
        if (!lanes(l, n->kids[0], v)) return NULL;
        const char *op = sv_eq_cstr(n->text, "vaddv") ? "add" : n->text.ptr + 7;
        for (uint32_t i = 1; i < n->kids[0]->type->count; i++) {
            if (strcmp(op, "add") == 0) v[0] = op2(l, "add", v[0], v[i]);
            else if (strcmp(op, "mul") == 0) v[0] = op2(l, "mul", v[0], v[i]);
            else if (strcmp(op, "and") == 0) v[0] = op2(l, "and", v[0], v[i]);
            else if (strcmp(op, "or") == 0) v[0] = op2(l, "or", v[0], v[i]);
            else if (strcmp(op, "xor") == 0) v[0] = op2(l, "xor", v[0], v[i]);
            else if (strcmp(op, "minimum") == 0) v[0] = ieee_minmax(l, false, of->size, v[0], v[i]);
            else if (strcmp(op, "maximum") == 0) v[0] = ieee_minmax(l, true, of->size, v[0], v[i]);
            else if (strcmp(op, "min") == 0)
                v[0] = of->kind == CB_T_FLOAT ? op2(l, "int_minnum", v[0], v[i]) : chosen(l, compared(l, CB_OP_LT, of, v[0], v[i]), v[0], v[i]);
            else v[0] = of->kind == CB_T_FLOAT ? op2(l, "int_maxnum", v[0], v[i]) : chosen(l, compared(l, CB_OP_GT, of, v[0], v[i]), v[0], v[i]);
        }
        return v[0];
    }
    if (sv_starts_with_cstr(n->text, "elementwise_")) {
        IrValue *a = value(l, n->kids[0]);
        IrValue *b = n->kid_count > 1 ? value(l, n->kids[1]) : NULL;
        IrValue *c = n->kid_count > 2 ? value(l, n->kids[2]) : NULL;
        return lane_op(l, n->text, n->type, a, b, c);
    }
    IrValue *v = value(l, n->kids[0]);
    if (!v) return NULL;
    if (sv_starts_with_cstr(n->text, "fmax")) return op2(l, "int_maxnum", v, value(l, n->kids[1]));
    if (sv_starts_with_cstr(n->text, "fmin")) return op2(l, "int_minnum", v, value(l, n->kids[1]));
    if (sv_starts_with_cstr(n->text, "fdim")) {
        IrValue *b = value(l, n->kids[1]);
        if (!b) return NULL;
        IrValue *gt = compare(l, "fcmp_ogt", v, b);
        IrValue *uno = compare(l, "fcmp_uno", v, b);
        return choose_val(l, gt, op2(l, "fsub", v, b), choose_val(l, uno, op2(l, "fadd", v, b), fp_const(l, v->ty, n->type->size, 0.0)));
    }
    if (sv_starts_with_cstr(n->text, "fmod")) return op2(l, "frem", v, value(l, n->kids[1]));
    if (sv_starts_with_cstr(n->text, "lrint") || sv_starts_with_cstr(n->text, "llrint"))
        return to(l, "fptosi", op1(l, "int_rint", v), l->ints[3]);
    if (sv_starts_with_cstr(n->text, "lround") || sv_starts_with_cstr(n->text, "llround"))
        return to(l, "fptosi", op1(l, "int_round", v), l->ints[3]);
    if (sv_starts_with_cstr(n->text, "fma")) {
        IrValue *b = value(l, n->kids[1]), *c = value(l, n->kids[2]);
        return fused(l, v, b, false, c, false);
    }
    if (sv_starts_with_cstr(n->text, "copysign")) return op2(l, "int_copysign", v, value(l, n->kids[1]));
    if (sv_starts_with_cstr(n->text, "fabs")) return op1(l, "int_fabs", v);
    if (sv_starts_with_cstr(n->text, "sqrt")) return op1(l, "int_sqrt", v);
    if (sv_starts_with_cstr(n->text, "ceil")) return op1(l, "int_ceil", v);
    if (sv_starts_with_cstr(n->text, "floor")) return op1(l, "int_floor", v);
    if (sv_starts_with_cstr(n->text, "trunc")) return op1(l, "int_trunc", v);
    if (sv_starts_with_cstr(n->text, "roundeven")) return roundeven_val(l, v, n->type->size);
    if (sv_starts_with_cstr(n->text, "round")) return op1(l, "int_round", v);
    if (sv_starts_with_cstr(n->text, "rint")) return op1(l, "int_rint", v);
    if (sv_starts_with_cstr(n->text, "nearbyint")) return op1(l, "int_nearbyint", v);
    if (sv_starts_with_cstr(n->text, "sin")) return op1(l, "int_sin", v);
    if (sv_starts_with_cstr(n->text, "cos")) return op1(l, "int_cos", v);
    if (sv_starts_with_cstr(n->text, "exp2")) return op1(l, "int_exp2", v);
    if (sv_starts_with_cstr(n->text, "exp")) return op1(l, "int_exp", v);
    if (sv_starts_with_cstr(n->text, "log10")) return op1(l, "int_log10", v);
    if (sv_starts_with_cstr(n->text, "log2")) return op1(l, "int_log2", v);
    if (sv_starts_with_cstr(n->text, "log")) return op1(l, "int_log", v);
    if (sv_starts_with_cstr(n->text, "bswap")) return op1(l, "int_bswap", v);
    if (sv_starts_with_cstr(n->text, "bitreverse") || sv_starts_with_cstr(n->text, "arm_rbit"))
        return bitreverse_val(l, v, n->type->size);
    if (sv_eq_cstr(n->text, "abs") || sv_eq_cstr(n->text, "labs") || sv_eq_cstr(n->text, "llabs") || sv_eq_cstr(n->text, "imaxabs")) {
        IrValue *sign = op2(l, "ashr", v, int_value(l, n->type->size, n->type->size * 8 - 1));
        return op2(l, "sub", op2(l, "xor", v, sign), sign);
    }
    if (sv_starts_with_cstr(n->text, "rotateleft") || sv_starts_with_cstr(n->text, "rotateright")) {
        const bool left = sv_starts_with_cstr(n->text, "rotateleft");
        const uint64_t sz = n->type->size, width = sz * 8;
        IrValue *amt = value(l, n->kids[1]);
        if (!amt) return NULL;
        const uint64_t csz = sz < 4 ? 4 : sz;
        IrValue *x = sz < 4 ? to(l, "zext", v, l->ints[2]) : v;
        IrValue *s = op2(l, "and", sz < 4 ? to(l, "zext", amt, l->ints[2]) : amt, int_value(l, csz, width - 1));
        IrValue *inv = op2(l, "and", op2(l, "sub", int_value(l, csz, 0), s), int_value(l, csz, width - 1));
        IrValue *rot = op2(l, "or", op2(l, left ? "shl" : "lshr", x, s), op2(l, left ? "lshr" : "shl", x, inv));
        return sz < 4 ? to(l, "trunc", rot, int_ty(l, sz)) : rot;
    }
    const uint64_t isz = n->kids[0]->type->size;
    if (sv_starts_with_cstr(n->text, "ffs")) {
        IrValue *tz = op2(l, "int_cttz", v, irb_int(&l->b, l->bit, 0));
        IrValue *tz32 = isz < 4 ? to(l, "zext", tz, l->ints[2]) : isz > 4 ? to(l, "trunc", tz, l->ints[2]) : tz;
        return chosen(l, compare(l, "cmp_eq", v, int_value(l, isz, 0)), int_value(l, 4, 0), op2(l, "add", tz32, int_value(l, 4, 1)));
    }
    if (sv_starts_with_cstr(n->text, "clrsb") || sv_starts_with_cstr(n->text, "arm_cls")) {
        IrValue *sign = op2(l, "ashr", v, int_value(l, isz, isz * 8 - 1));
        IrValue *lz = op2(l, "int_ctlz", op2(l, "xor", v, sign), irb_int(&l->b, l->bit, 0));
        IrValue *lz32 = isz < 4 ? to(l, "zext", lz, l->ints[2]) : isz > 4 ? to(l, "trunc", lz, l->ints[2]) : lz;
        return op2(l, "sub", lz32, int_value(l, 4, 1));
    }
    if (sv_starts_with_cstr(n->text, "parity")) {
        IrValue *pc = op1(l, "int_ctpop", v);
        IrValue *pc32 = isz < 4 ? to(l, "zext", pc, l->ints[2]) : isz > 4 ? to(l, "trunc", pc, l->ints[2]) : pc;
        return op2(l, "and", pc32, int_value(l, 4, 1));
    }
    IrValue *counted;
    if (sv_starts_with_cstr(n->text, "popcount")) counted = op1(l, "int_ctpop", v);
    else counted = op2(l, sv_starts_with_cstr(n->text, "clz") || sv_starts_with_cstr(n->text, "arm_clz") ? "int_ctlz" : "int_cttz",
                       v, irb_int(&l->b, l->bit, 0));
    IrValue *cnt32 = isz < 4 ? to(l, "zext", counted, l->ints[2]) : isz > 4 ? to(l, "trunc", counted, l->ints[2]) : counted;
    if ((sv_eq_cstr(n->text, "clzg") || sv_eq_cstr(n->text, "ctzg")) && n->kid_count == 2) {
        IrValue *fb = value(l, n->kids[1]);
        return chosen(l, compare(l, "cmp_eq", v, int_value(l, isz, 0)), fb, cnt32);
    }
    return cnt32;
}

static IrValue *address(Low *l, const CbNode *n) {
    const CbNode *kid = n->kids[0];
    if (kid->type->kind == CB_T_FUNC) {
        if (kid->kind != CB_GLOBAL) return value(l, kid);
        IrFunc *f = function(l, kid);
        if (!f) return NULL;
        store(l, irb_func_ref(&l->b, f), scratch(l));
        return load(l, scratch(l), l->pointer);
    }
    if (kid->type->kind == CB_T_OBJECT) return NO(l, "the address of a variable with an object");
    return place_raw(l, place_of(l, kid));
}

static IrValue *value_inside(Low *l, const CbNode *n) {
    if (is_computed(n)) return vector_value(l, n);
    switch (n->kind) {
    case CB_INT:
        if (cb_is_address(n->type)) return as_pointer(l, word_value(l, n->number));
        return int_value(l, n->type->size, n->number);
    case CB_FLOAT: return float_value(l, n);
    case CB_STRING: return irb_string(&l->b, n->text, IR_STR_C);
    case CB_ZERO: return UNKNOWN(l, "a value that is missing");
    case CB_PARAM: case CB_LOCAL: case CB_GLOBAL: case CB_MEMBER: case CB_DEREF: case CB_INDEX:
        if (n->type->kind == CB_T_OBJECT && !may_read_object(n)) return NO(l, "an object that lies outside of the function");
        return load_place(l, place_of(l, n), n->type);
    case CB_LANE: return lane_value(l, n);
    case CB_BITS: return bits_value(l, n);
    case CB_ADDR: return address(l, n);
    case CB_UNARY: return unary(l, n);
    case CB_BINARY: return binary(l, n);
    case CB_ASSIGN: return assign(l, n);
    case CB_COND: return conditional(l, n);
    case CB_CAST: return cast(l, n);
    case CB_COMPOUND: return compound(l, n);
    case CB_CALL: return call(l, n);
    case CB_BUILTIN: return known_function(l, n);
    case CB_STMT_EXPR: {
        const CbNode *b = n->kids[0];
        uint32_t last = b->kid_count - 1;
        if (n->type->kind == CB_T_VOID) { statement(l, b); return NULL; }
        for (uint32_t i = 0; i < last; i++) if (!statement(l, b->kids[i])) return NULL;
        if (!l->b.block) return nothing(l, scalar_ty(l, n->type));
        return value(l, b->kids[last]->kids[0]);
    }
    default: return NO(l, "code that is not translated");
    }
}

static IrValue *value(Low *l, const CbNode *n) {
    if (!deeper(l)) return NULL;
    IrValue *v = value_inside(l, n);
    l->depth--;
    return v;
}

/* ---- Statements ---- */

static bool return_statement(Low *l, const CbNode *n) {
    if (n->kid_count) {
        const CbNode *kid = n->kids[0];
        if (kid->kind == CB_COMPOUND || is_computed(kid)) {
            if (!initialize(l, kid, slot_raw(l, &l->result))) return false;
        } else {
            IrValue *v = value(l, kid);
            if (l->failed) return false;
            if (kid->type->kind != CB_T_VOID)
                store_place(l, v, cb_is_scalar(kid->type) ? (Place){.addr = l->result.alloc}
                                                          : (Place){.raw = slot_raw(l, &l->result)}, kid->type);
        }
    }
    jump(l, &l->exit);
    irb_at(&l->b, NULL);
    return true;
}

static bool declaration(Low *l, const CbNode *n) {
    const CbType *t = l->body->locals[n->index];
    Slot *s = local_slot(l, n->index);
    if (!s) return false;
    const CbNode *kid = n->kid_count ? n->kids[0] : NULL;
    if (t->kind == CB_T_OBJECT) {
        IrValue *v = kid && !is_zero(kid) ? forgotten(l, retained(l, value(l, kid), l->object))
                                          : as_pointer(l, word_value(l, 0));
        take_over(l, s, v);
        return !l->failed;
    }
    if (!kid) return true;
    if (kid->kind == CB_ZERO && cb_is_scalar(t)) {
        if (t->kind == CB_T_FLOAT) irb_store(&l->b, irb_float(&l->b, s->alloc->ty, 0), s->alloc, IR_F_INIT);
        else return zero_memory(l, slot_raw(l, s), t->size);
        return true;
    }
    if (cb_is_scalar(t)) {
        store_place(l, value(l, kid), (Place){.addr = s->alloc}, t);
        return !l->failed;
    }
    return initialize(l, kid, slot_raw(l, s));
}

static bool if_statement(Low *l, const CbNode *n) {
    Label yes = {0}, no_ = {0}, end = {0};
    if (l->b.block) branch(l, n->kids[0], &yes, &no_);
    place(l, &yes);
    if (!statement(l, n->kids[1])) return false;
    if (n->kid_count < 3) { place(l, &no_); return !l->failed; }
    jump(l, &end);
    irb_at(&l->b, NULL);
    place(l, &no_);
    if (!statement(l, n->kids[2])) return false;
    place(l, &end);
    return !l->failed;
}

static bool is_missing(const CbNode *n) { return n->kind == CB_BLOCK && !n->kid_count; }

/* All three kinds of loops. `test` and `step` may be NULL. */
static bool loop(Low *l, const CbNode *test, const CbNode *step, const CbNode *body, bool body_first) {
    Label top = {0}, start = {0}, cont = {0}, end = {0};
    const Target here = {.brk = &end, .cont = &cont, .up = l->target};
    Label *first = body_first ? &start : &top;
    if (!l->b.block) *first = (Label){.block = irb_block(&l->b), .used = true};         /* a case inside gets here later */
    place(l, first);
    if (!body_first && test) { branch(l, test, &start, &end); place(l, &start); }
    l->target = &here;
    if (!statement(l, body)) return false;
    l->target = here.up;
    place(l, &cont);
    if (step && l->b.block && !statement(l, step)) return false;
    if (body_first && l->b.block) branch(l, test, &start, &end);
    else jump(l, &top);
    irb_at(&l->b, NULL);
    place(l, &end);
    return !l->failed;
}

/* The labels that belong to this switch, in the order in which their places come. */
static void find_cases(Low *l, const CbNode *n, Switch *s, uint32_t *cap) {
    if (cb_nests(n) && n->op) for (uint32_t i = 0; i < n->kid_count; i++) find_cases(l, n->kids[i], s, cap);
    if (n->kind != CB_CASE) return;
    if (s->count == *cap) {
        const CbNode **more = ONE_NEW_N(l->cx->scratch, const CbNode *, *cap = *cap ? *cap * 2 : 16);
        if (s->count) memcpy(more, s->cases, s->count * sizeof *more);
        s->cases = more;
    }
    s->cases[s->count++] = n;
}

static bool switch_statement(Low *l, const CbNode *n) {
    Switch s = {0}, *outer = l->cases;
    Label end = {0};
    const Target here = {.brk = &end, .cont = l->target ? l->target->cont : NULL, .up = l->target};
    uint32_t cap = 0;
    find_cases(l, n->kids[1], &s, &cap);
    s.labels = ONE_NEW_N(l->cx->scratch, Label, s.count ? s.count : 1);
    IrValue *v = value(l, n->kids[0]);
    if (!v || !l->b.block) return !l->failed;
    Label *other = &end;
    uint64_t size = n->kids[0]->type->size;
    for (uint32_t i = 0; i < s.count; i++) {
        if (s.cases[i]->op) { other = &s.labels[i]; continue; }
        IrValue *same = compare(l, "cmp_eq", v, int_value(l, size, s.cases[i]->number));
        IrBlock *next = irb_block(&l->b);
        s.labels[i] = (Label){.block = irb_block(&l->b), .used = true};
        irb_cond_br(&l->b, same, s.labels[i].block, next);
        irb_at(&l->b, next);
    }
    jump(l, other);
    irb_at(&l->b, NULL);
    l->target = &here;
    l->cases = &s;
    bool ok = statement(l, n->kids[1]);
    l->target = here.up;
    l->cases = outer;
    if (ok && s.next != s.count) return NO(l, "a case that lies inside another statement") != NULL;
    place(l, &end);
    return ok;
}

static bool leave_loop(Low *l, Label *to_label) {
    if (!to_label) return NO(l, "a break outside of a loop") != NULL;
    jump(l, to_label);
    irb_at(&l->b, NULL);
    return true;
}

static bool statement(Low *l, const CbNode *n) {
    if (l->failed) return false;
    if (!l->b.block && n->kind != CB_CASE && !(cb_nests(n) && n->op)) return true;      /* nothing gets here */
    switch (n->kind) {
    case CB_BLOCK:
        for (uint32_t i = 0; i < n->kid_count; i++) if (!statement(l, n->kids[i])) return false;
        return true;
    case CB_CASE: {
        Switch *s = l->cases;
        if (!s || s->next >= s->count || s->cases[s->next] != n) return NO(l, "a case that lies inside another statement") != NULL;
        place(l, &s->labels[s->next++]);
        return true;
    }
    case CB_DECL: return declaration(l, n);
    case CB_EXPR: value(l, n->kids[0]); return !l->failed;
    case CB_IF: return if_statement(l, n);
    case CB_RETURN: return return_statement(l, n);
    case CB_WHILE: return loop(l, n->kids[0], NULL, n->kids[1], false);
    case CB_DO: return loop(l, n->kids[1], NULL, n->kids[0], true);
    case CB_FOR:
        if (!statement(l, n->kids[0])) return false;
        return loop(l, is_missing(n->kids[1]) ? NULL : n->kids[1], is_missing(n->kids[2]) ? NULL : n->kids[2], n->kids[3],
                    false);
    case CB_SWITCH: return switch_statement(l, n);
    case CB_BREAK: return leave_loop(l, l->target ? l->target->brk : NULL);
    case CB_CONTINUE: return leave_loop(l, l->target ? l->target->cont : NULL);
    default: return NO(l, "code that is not translated") != NULL;
    }
}

/* ---- The function ---- */

bool cb_lower(IrModule *m, IrFunc *f, const CbBody *body) {
    OneCx *cx = m->cx;
    Low low = {.cx = cx, .m = m, .body = body}, *l = &low;
    static const char *const names[4] = {"Int8", "Int16", "Int32", "Int64"};
    for (int i = 0; i < 4; i++) l->ints[i] = ty_builtin(cx, names[i]);
    l->word = ty_builtin(cx, "Word");
    l->bit = ty_builtin(cx, "Int1");
    l->pointer = ty_builtin(cx, "RawPointer");
    l->object = ty_optional(cx, ty_exist(cx, NULL, 0, NULL, true, NULL, 0));
    l->params = ONE_NEW_N(cx->scratch, Slot, body->type->param_count + 1);
    l->locals = ONE_NEW_N(cx->scratch, Slot, body->local_count + 1);
    l->b = ir_builder(f);
    l->entry = l->b.block;
    if (!l->entry || !enter(l)) { f->refused = true; return false; }
    IrBlock *start = irb_block(&l->b);
    irb_at(&l->b, start);
    statement(l, body->root);
    if (!l->failed) leave(l);
    irb_at(&l->b, l->entry);
    irb_br(&l->b, start, NULL, 0);
    irb_at(&l->b, NULL);
    f->refused |= l->failed;
    return !l->failed;
}

bool lw_make_inline_c(IrModule *m, RqItem *item) {
    const Dcl *d = item->key.decl;
    const TlFuncRef ref = {.decl = d, .entry = TL_ENTRY_SELF, .foreign = true};
    const CbBody *body = cb_parse(m->cx, d);
    if (!body) return false;
    const IrSig *sig = tl_sig_of(m->cx, ref);
    if (!sig)
        return one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_INLINE_C, item->loc,
                          "inline C function: its signature is not known");
    IrFunc *f = ir_func(m, item->symbol, item->link.linkage, sig, d);
    if (!f) return false;
    f->loc = item->loc;
    return cb_lower(m, f, body);
}
