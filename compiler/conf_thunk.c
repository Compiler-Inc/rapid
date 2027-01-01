/*
 * conf_thunk.c - functions that turn one calling convention into another.
 *
 * A witness thunk is called with the convention of a requirement, where Self and the associated types are opaque, and
 * calls the function that meets it with that function's own convention. The conventions come from conf_abi.h. There
 * are two ways to write a thunk:
 *
 *   - If every argument and result is already where the callee wants it, except for self, only self is moved.
 *   - Otherwise all arguments are stored to the frame. Then each value has an address, whatever its convention was, and
 *     the arguments of the callee are loaded, copied, converted or passed by address from there. Results go the
 *     opposite way.
 *
 * Function values inside the arguments may need another convention too (their parameters may be opaque on one side).
 * Such a value is wrapped in a closure whose function is one more thunk of the second kind.
 *
 * Registers in the second kind: x28 is the start of the frame's slots, x29 the frame record, x23 and x24 are the
 * operands of value operations, x25 is free across calls. x9-x17 are scratch.
 */
#include "conf.h"
#include "conf_abi.h"

#include <stdio.h>
#include <string.h>

/* Declared in rt_source.h, which needs the syntax tree. */
const RtDecl *rt_std_decl(RtEmit *e, const char *name);

enum { SLOTS = 28, DST = 23, SRC = 24, SAVED_BYTES = 80 };

/* ---- Forms ---- */

/* One side of a thunk: a convention and what its type parameters stand for. */
typedef struct {
    ConfSignature sig;
    ConfAbi abi;
    const RtType *const *args;
    size_t nargs;
} Side;

/* How a value is lowered: by a type of one side, or as the value of a type parameter (then `type` is the type that the
 * parameter stands for, in terms of the thunk). */
typedef struct {
    const Side *side;
    const RtType *type;
    bool opaque;
} Form;

/* Where a value is: at a frame slot, or at an address that is stored in one. */
typedef struct {
    bool pointer;
    uint32_t slot, offset;
} Loc;

/* A value that the thunk has. A tuple that was taken apart has parts and no place of its own. */
typedef struct Value {
    Form form;
    const RtType *type;         /* in terms of the thunk */
    Loc at;
    bool owned;                 /* we must consume it */
    bool is_inout;
    struct Value *parts;        /* not NULL if taken apart, even for () */
    size_t nparts;
} Value;

/* Something to do after the call. */
typedef struct {
    Value from;
    Loc to;
    Form to_form;
    const RtType *to_type;
} Move;

typedef enum { CALL_SYMBOL = 0, CALL_VTABLE, CALL_LOOKUP, CALL_CLOSURE } CalleeKind;

typedef struct {
    CalleeKind kind;
    const char *symbol;         /* SYMBOL; LOOKUP: the method descriptor */
    const char *cls;            /* LOOKUP: the class descriptor */
    uint32_t offset;            /* VTABLE */
    bool masked;                /* the object may be one of Objective-C */
    bool metatype;              /* self is the metadata itself */
    uint32_t slot;              /* CLOSURE: function and context. Otherwise the function's address after a lookup */
} Callee;

/* A closure body that is emitted after the current function. */
typedef struct Pending {
    struct Pending *next;
    const char *symbol;
    Side outer, inner;
    const RtType *type;
    RtEnv env;
    size_t env_words;
} Pending;

typedef struct {
    RtEmit *e;
    MeBuilder *m;
    int t;
    const char *symbol;
    const ConfConformance *c;   /* NULL in closures */
    const Side *outer;
    uint32_t used;              /* bytes of the frame */
    size_t frame_at;            /* the two instructions that make it */
    bool open;
    Loc *params;                /* where the outer leaves are */
    Loc *generics;
    Loc *results;               /* addresses for formal results; places in `home` for others */
    Loc home;                   /* the direct results as one tuple */
    Loc error;
    uint32_t context;           /* slot with the closure's context, or a coroutine's buffer */
    RtEnv env;
    size_t env_words;
    Value *cleanups;
    size_t ncleanups, cap_cleanups;
    Move *moves;
    size_t nmoves, cap_moves;
    Pending **pending;
    unsigned *counter;
    bool frame_escapes;         /* the callee got an address in our frame */
} Thunk;

static void *grow(RtEmit *e, const void *old, size_t count, size_t *cap, size_t size) {
    size_t n = *cap ? *cap * 2u : 8u;
    void *p = arena_alloc(e->arena, n * size, 16);
    if (count) memcpy(p, old, count * size);
    *cap = n;
    return p;
}
#define PUSH(e, list, count, cap, item) do { \
        if ((count) == (cap)) (list) = grow((e), (list), (count), &(cap), sizeof(*(list))); \
        (list)[(count)++] = (item); \
    } while (0)

/* ---- Instructions ---- */

static void put(Thunk *k, uint32_t word) { me_emit_u32(k->m, k->t, word); }

static void mov(Thunk *k, int to, int from) { if (to != from) put(k, me_mov_x(to, from)); }

/* rd = rn + off for any offset. Uses only rd. rn may be sp. */
static void add_to(Thunk *k, int rd, int rn, uint32_t off) {
    if (off >> 24) { me_fail(k->m, "thunk: frame too large"); return; }
    if (off >> 12) {
        put(k, me_add_imm(rd, rn, off >> 12) | 1u << 22);
        rn = rd;
        off &= 4095u;
        if (!off) return;
    }
    if (off || rd != rn) put(k, me_add_imm(rd, rn, off));
}

/* Moves 1, 2, 4 or 8 bytes. Uses x17 for offsets that do not fit. */
static void access(Thunk *k, bool store, bool fp, int reg, int base, uint32_t off, uint32_t size) {
    uint32_t scale = size == 16 ? 4 : size == 8 ? 3 : size == 4 ? 2 : size == 2 ? 1 : 0;
    if (off % size || off / size > 4095u) {
        add_to(k, 17, base, off);
        base = 17;
        off = 0;
    }
    uint32_t op = 0x39000000u | (fp ? 1u << 26 : 0) | (store ? 0 : 1u << 22);
    if (size == 16) op |= 1u << 23;     /* q registers */
    else op |= scale << 30;
    put(k, op | (off / size) << 10 | (uint32_t)base << 5 | (uint32_t)reg);
}

static void load(Thunk *k, int reg, int base, uint32_t off) { access(k, false, false, reg, base, off, 8); }
static void store(Thunk *k, int reg, int base, uint32_t off) { access(k, true, false, reg, base, off, 8); }

/* Moves exactly the bytes of a unit between a register and the value at base + off. Uses x16 and x17. */
static void move_unit(Thunk *k, bool is_store, const ConfUnit *u, int reg, int base, uint32_t off) {
    if (u->fp) { access(k, is_store, true, reg, base, off + u->offset, u->size); return; }
    if (u->size == 16) {
        access(k, is_store, false, reg, base, off + u->offset, 8);
        access(k, is_store, false, reg + 1, base, off + u->offset + 8u, 8);
        return;
    }
    uint32_t left = u->end - u->first, at = u->first;
    bool first = true;
    while (left) {
        uint32_t n = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        while (at % n) n /= 2;
        uint32_t shift = 8u * (at - u->offset);
        int r = shift || (!is_store && !first) ? 16 : reg;
        if (is_store) {
            if (shift) put(k, 0xD340FC00u | shift << 16 | (uint32_t)reg << 5 | 16u);        /* lsr x16, reg, #shift */
            access(k, true, false, r, base, off + at, n);
        } else {
            access(k, false, false, r, base, off + at, n);
            if (r == 16)                /* reg = x16 << shift, or'ed to what is there */
                put(k, 0xAA100000u | shift << 10 | (uint32_t)(first ? 31 : reg) << 5 | (uint32_t)reg);
        }
        first = false;
        at += n;
        left -= n;
    }
}

static uint32_t slot(Thunk *k, uint32_t size, uint32_t align) {
    if (align < 8) align = 8;
    k->used = (k->used + align - 1u) / align * align;
    uint32_t at = k->used;
    k->used += (size + 7u) & ~7u;
    if (k->used >> 23 || size >> 23) me_fail(k->m, "thunk: frame too large");
    return at;
}

static Loc frame_loc(uint32_t at) { return (Loc){ false, at, 0 }; }
static Loc at_offset(Loc l, uint32_t off) { l.offset += off; return l; }

/* A base register for the memory at `l`, and the rest of the offset. Uses `reg`. */
static int loc_base(Thunk *k, Loc l, int reg, uint32_t *off) {
    *off = l.offset;
    if (!l.pointer) { *off += l.slot; return SLOTS; }
    load(k, reg, SLOTS, l.slot);
    return reg;
}

static void loc_address(Thunk *k, int reg, Loc l) {
    uint32_t off;
    int base = loc_base(k, l, reg, &off);
    add_to(k, reg, base, off);
}

/* Bitwise copy of a known size. */
static void copy_bytes(Thunk *k, Loc to, Loc from, uint32_t size) {
    if (!size || (to.pointer == from.pointer && to.slot == from.slot && to.offset == from.offset)) return;
    if (size > 256) {
        loc_address(k, 0, to);
        loc_address(k, 1, from);
        me_emit_mov_imm64(k->m, k->t, 2, size);
        me_emit_bl(k->m, k->t, "_memcpy");
        return;
    }
    uint32_t a, b;
    int x = loc_base(k, from, 14, &a), y = loc_base(k, to, 15, &b);
    for (uint32_t at = 0; at < size;) {
        uint32_t n = size - at >= 8 ? 8 : size - at >= 4 ? 4 : size - at >= 2 ? 2 : 1;
        if ((a + at) % n || (b + at) % n) n = 1;
        access(k, false, false, 9, x, a + at, n);
        access(k, true, false, 9, y, b + at, n);
        at += n;
    }
}

static void begin_function(Thunk *k) {
    cg_emit_align_text(k->e->mod);
    me_def_here(k->m, k->symbol, k->t, false, false, false);
}

static void open_frame(Thunk *k) {
    static const uint8_t pairs[4][2] = { { 27, 28 }, { 25, 26 }, { 23, 24 }, { 19, 20 } };
    put(k, 0xA9BB7BFDu);        /* stp x29, x30, [sp, #-80]! */
    for (uint32_t i = 0; i < 4; i++)
        put(k, 0xA9000000u | (2u + 2u * i) << 15 | (uint32_t)pairs[i][1] << 10 | 31u << 5 | pairs[i][0]);
    put(k, me_add_imm(29, 31, 0));
    k->frame_at = k->m->secs[k->t].len;
    put(k, 0);
    put(k, 0);
    put(k, me_add_imm(SLOTS, 31, 0));
    k->open = true;
}

static void leave_frame(Thunk *k) {
    static const uint8_t pairs[4][2] = { { 27, 28 }, { 25, 26 }, { 23, 24 }, { 19, 20 } };
    put(k, me_add_imm(31, 29, 0));
    for (uint32_t i = 0; i < 4; i++)
        put(k, 0xA9400000u | (2u + 2u * i) << 15 | (uint32_t)pairs[i][1] << 10 | 31u << 5 | pairs[i][0]);
    put(k, 0xA8C57BFDu);        /* ldp x29, x30, [sp], #80 */
    put(k, 0xD65F03C0u);
}

/* The size of the frame is known at the end. */
static void finish_frame(Thunk *k) {
    if (!me_ok(k->m) || !k->open) return;
    uint32_t size = (k->used + 15u) & ~15u;
    uint32_t w[2] = { me_sub_imm(31, 31, size >> 12) | 1u << 22, me_sub_imm(31, 31, size & 4095u) };
    memcpy(k->m->secs[k->t].data + k->frame_at, w, sizeof(w));
}

/* ---- Types on both sides ---- */

static bool is_optional(const RtType *t) {
    return t->kind == RT_TY_NOMINAL && t->decl->kind == RT_DECL_ENUM && t->nargs == 1 && t->decl->ncases == 2 &&
           strcmp(t->decl->name, "Optional") == 0 && t->decl->parent && t->decl->parent->kind == RT_DECL_MODULE &&
           strcmp(t->decl->parent->name, "Swift") == 0;
}

/* The associated type `name` of `base` if the conformance, or one that it refers to, says what it is. */
static const RtType *find_associated(const ConfConformance *c, const RtType *base, const RtDecl *proto,
                                     const char *name) {
    if (conf_same_type(c->type, base) && c->proto->decl == proto) {
        for (size_t i = 0; i < c->proto->nassocs; i++)
            if (strcmp(c->proto->assocs[i].name, name) == 0) return c->assoc_types[i];
        return NULL;
    }
    for (size_t i = 0; c->refs && i < c->proto->nreqs; i++) {
        const RtType *t = c->refs[i].own ? find_associated(c->refs[i].own, base, proto, name) : NULL;
        if (t) return t;
    }
    return NULL;
}

/* Replaces associated types that are known. */
static const RtType *resolve(RtEmit *e, const ConfConformance *c, const RtType *t) {
    if (!t || !c) return t;
    if (t->kind == RT_TY_ASSOC) {
        const RtType *base = resolve(e, c, t->result);
        const RtType *found = find_associated(c, base, t->proto, t->name);
        if (found) return resolve(e, c, found);
        if (base == t->result) return t;
        RtType *n = ARENA_ALLOC(e->arena, RtType);
        *n = *t;
        n->result = base;
        return n;
    }
    RtType n = *t;
    bool changed = false;
#define RES(x) do { const RtType *r_ = resolve(e, c, (x)); changed = changed || r_ != (x); (x) = r_; } while (0)
    if (t->nargs) {
        const RtType **copy = ARENA_ALLOC_N(e->arena, const RtType *, t->nargs);
        for (size_t i = 0; i < t->nargs; i++) { copy[i] = t->args[i]; RES(copy[i]); }
        n.args = copy;
    }
    if (t->nelems) {
        RtElem *copy = ARENA_ALLOC_N(e->arena, RtElem, t->nelems);
        for (size_t i = 0; i < t->nelems; i++) { copy[i] = t->elems[i]; RES(copy[i].type); }
        n.elems = copy;
    }
    RES(n.result);
    RES(n.error);
    RES(n.superclass);
#undef RES
    if (!changed) return t;
    RtType *out = ARENA_ALLOC(e->arena, RtType);
    *out = n;
    return out;
}

/* What a form's type is in the thunk. */
static const RtType *actual(Thunk *k, Form f) {
    if (f.opaque || !f.side) return f.type;
    return resolve(k->e, k->c, conf_substitute(k->e, f.type, f.side->sig.sig, f.side->args, f.side->nargs));
}

/* An associated type of something that is not a parameter: the other side knows better. */
static bool vague(const RtType *t) {
    if (!t) return false;
    if (t->kind == RT_TY_ASSOC) {
        const RtType *root = t;
        while (root->kind == RT_TY_ASSOC) root = root->result;
        return root->kind != RT_TY_PARAM;
    }
    for (size_t i = 0; i < t->nargs; i++) if (vague(t->args[i])) return true;
    for (size_t i = 0; i < t->nelems; i++) if (vague(t->elems[i].type)) return true;
    return vague(t->result) || vague(t->error);
}

/* A type parameter that is not a class passes on whatever it stands for in the most general form. */
static Form settle(Form f, const RtType *type) {
    if (!f.opaque && (f.type->kind == RT_TY_PARAM || f.type->kind == RT_TY_ASSOC) &&
        !conf_is_class_bound(f.type, &f.side->sig)) {
        f.type = type;
        f.opaque = true;
    }
    return f;
}

/* The form of an element of a tuple, the payload of an optional and the like. */
static Form inner_form(Form f, const RtType *part, const RtType *actual_part) {
    return (Form){ f.side, f.opaque ? actual_part : part, f.opaque };
}

static bool same_place(const ConfPlace *a, const ConfPlace *b) {
    return a->where == b->where && a->unit.offset == b->unit.offset && a->unit.size == b->unit.size &&
           a->unit.first == b->unit.first && a->unit.end == b->unit.end && a->unit.fp == b->unit.fp &&
           (a->where == CONF_ON_STACK ? a->stack == b->stack : a->reg == b->reg);
}

static bool same_slot(const ConfSlot *a, const ConfSlot *b) {
    if (a->passing != b->passing || a->formal_address != b->formal_address || a->is_inout != b->is_inout ||
        a->owned != b->owned || a->nplaces != b->nplaces || a->offset != b->offset) return false;
    for (size_t i = 0; i < a->nplaces; i++)
        if (!same_place(&a->places[i], &b->places[i])) return false;
    return true;
}

/* Results travel in the same way. */
static bool same_results(const ConfAbi *a, const ConfAbi *b) {
    if (a->nresults != b->nresults || a->nreturned != b->nreturned || a->buffered != b->buffered ||
        a->coroutine != b->coroutine || a->direct_size != b->direct_size) return false;
    for (size_t i = 0; i < a->nresults; i++)
        if (!same_slot(&a->results[i], &b->results[i])) return false;
    for (size_t i = 0; i < a->nreturned; i++)
        if (!same_place(&a->returned[i], &b->returned[i])) return false;
    return true;
}

static bool closure_side(Thunk *k, Form f, Side *out) {
    memset(out, 0, sizeof(*out));
    conf_closure_signature(f.type, f.opaque || !f.side ? NULL : f.side->sig.sig, f.opaque, &out->sig);
    if (f.side && !f.opaque) {
        out->sig.also = f.side->sig.also;
        out->sig.nalso = f.side->sig.nalso;
        out->args = f.side->args;
        out->nargs = f.side->nargs;
    }
    return conf_abi(k->e, &out->sig, &out->abi);
}

/* A tuple with the metatype of a struct: it takes no memory there, but does as soon as the tuple stands for a type
 * parameter. */
static bool thin_in_tuple(const RtType *t) {
    for (size_t i = 0; t->kind == RT_TY_TUPLE && i < t->nelems; i++) {
        const RtType *part = t->elems[i].type;
        if ((part->kind == RT_TY_METATYPE && conf_thin_metatype(part->result)) || thin_in_tuple(part)) return true;
    }
    return false;
}

/* Whether a value of `type` is represented in the same way in both forms. */
static bool same_form(Thunk *k, Form a, Form b, const RtType *type, bool *same) {
    a = settle(a, type);
    b = settle(b, type);
    *same = true;
    if ((a.opaque || b.opaque) && thin_in_tuple(type)) return rt_refuse(k->e, "thunk: a metatype in a tuple");
    if (a.opaque && b.opaque) return true;
    switch (type->kind) {
    case RT_TY_FUNC: {
        if (type->convention != RT_FN_THICK) return true;
        if (a.type->kind != RT_TY_FUNC || b.type->kind != RT_TY_FUNC || a.type->nelems != type->nelems ||
            b.type->nelems != type->nelems) return rt_refuse(k->e, "thunk: function types that do not correspond");
        Side x, y;
        if (!closure_side(k, a, &x) || !closure_side(k, b, &y)) return false;
        *same = x.abi.nparams == y.abi.nparams && same_results(&x.abi, &y.abi) && x.abi.async == y.abi.async &&
                x.abi.stack_bytes == y.abi.stack_bytes &&
                (x.abi.error_passing == y.abi.error_passing || y.abi.error_passing == CONF_ERR_NONE ||
                 x.abi.error_passing == CONF_ERR_NONE);
        for (size_t i = 0; *same && i < x.abi.nparams; i++) *same = same_slot(&x.abi.params[i], &y.abi.params[i]);
        if (*same && x.abi.error_passing == y.abi.error_passing && x.abi.error_passing >= CONF_ERR_DIRECT)
            *same = same_slot(&x.abi.error, &y.abi.error);
        for (size_t i = 0; *same && i < type->nelems; i++) {
            if (type->elems[i].variadic) continue;
            if (!same_form(k, inner_form(a, a.type->elems[i].type, type->elems[i].type),
                           inner_form(b, b.type->elems[i].type, type->elems[i].type), type->elems[i].type, same))
                return false;
        }
        return !*same || same_form(k, inner_form(a, a.type->result, type->result),
                                   inner_form(b, b.type->result, type->result), type->result, same);
    }
    case RT_TY_METATYPE: {
        bool thin_a = !a.opaque && a.type->kind == RT_TY_METATYPE && conf_thin_metatype(a.type->result);
        bool thin_b = !b.opaque && b.type->kind == RT_TY_METATYPE && conf_thin_metatype(b.type->result);
        *same = thin_a == thin_b;
        return true;
    }
    case RT_TY_TUPLE:
        if (a.type->kind != RT_TY_TUPLE || b.type->kind != RT_TY_TUPLE || a.type->nelems != type->nelems ||
            b.type->nelems != type->nelems) return rt_refuse(k->e, "thunk: tuple types that do not correspond");
        for (size_t i = 0; *same && i < type->nelems; i++)
            if (!same_form(k, inner_form(a, a.type->elems[i].type, type->elems[i].type),
                           inner_form(b, b.type->elems[i].type, type->elems[i].type), type->elems[i].type, same))
                return false;
        return true;
    case RT_TY_NOMINAL:
        if (!is_optional(type)) return true;
        if (!is_optional(a.type) || !is_optional(b.type))
            return rt_refuse(k->e, "thunk: optional types that do not correspond");
        return same_form(k, inner_form(a, a.type->args[0], type->args[0]), inner_form(b, b.type->args[0], type->args[0]),
                         type->args[0], same);
    default: return true;
    }
}

/* ---- Metadata and tables ---- */

/* Metadata of a type into x0. Self is what the caller passed: it may be a subclass. */
static bool metadata(Thunk *k, const RtType *t) {
    if (k->c && conf_same_type(t, k->c->type) && k->outer->abi.ngenerics) {
        load(k, 0, SLOTS, k->generics[k->outer->abi.ngenerics - 2u].slot);
        return true;
    }
    if (t->kind == RT_TY_METATYPE && t->result->kind == RT_TY_TUPLE && !t->result->nelems)
        return rt_refuse(k->e, "thunk: metatype of ()");
    return rt_emit_metadata(k->e, t, k->env.kind == RT_ENV_NONE ? NULL : &k->env, 0);
}

static bool table(Thunk *k, const RtType *t, const RtDecl *proto) {
    if (k->c && conf_same_type(t, k->c->type) && k->c->proto->decl == proto && k->outer->abi.ngenerics) {
        load(k, 0, SLOTS, k->generics[k->outer->abi.ngenerics - 1u].slot);
        return true;
    }
    return rt_emit_witness_table(k->e, t, proto, k->env.kind == RT_ENV_NONE ? NULL : &k->env);
}

/* A function of the value witness table at `offset` for the metadata in x`reg`, into x16. */
static void value_witness(Thunk *k, int reg, uint32_t offset) {
    put(k, 0xF85F8000u | (uint32_t)reg << 5 | 16u);     /* ldur x16, [reg, #-8] */
    load(k, 16, 16, offset);
    put(k, 0xD63F0200u);                                /* blr x16 */
}

/* ---- Values ---- */

static const RtLayout *layout(Thunk *k, const RtType *t) {
    /* Two words that nobody counts. */
    static const RtLayout kNoEscape = { .fixed = true, .size = 16, .stride = 16, .align = 8, .xi = 0x7FFFFFFF,
                                        .bitwise_takable = true };
    if (t->kind == RT_TY_FUNC && t->convention == RT_FN_THICK && !t->escaping) return &kNoEscape;
    const RtLayout *l = rt_layout(k->e, t, k->env.sig);
    if (!l) rt_refuse(k->e, "thunk: no layout for a type");
    return l;
}

/* The type is one reference with Swift's counting, or a function with its context, or an optional of these. */
static bool counted(const RtType *t, uint32_t *at) {
    if (is_optional(t)) t = t->args[0];
    *at = t->kind == RT_TY_FUNC ? 8 : 0;
    return (t->kind == RT_TY_FUNC && t->convention == RT_FN_THICK) || conf_native_class(t);
}

static bool value_op(Thunk *k, RtValueOp op, const RtType *t, Loc dst, Loc src) {
    uint32_t at, off;
    if (counted(t, &at)) {
        uint32_t size = at + 8u;
        int base;
        if (op == RT_OP_COPY_INIT || op == RT_OP_COPY_ASSIGN) {
            base = loc_base(k, src, 14, &off);
            load(k, 0, base, off + at);
            me_emit_bl(k->m, k->t, "_swift_retain");
        }
        if (op != RT_OP_DESTROY && op != RT_OP_COPY_INIT && op != RT_OP_TAKE_INIT) {
            base = loc_base(k, dst, 14, &off);
            load(k, 0, base, off + at);
        }
        if (op != RT_OP_DESTROY) copy_bytes(k, dst, src, size);
        else { base = loc_base(k, dst, 14, &off); load(k, 0, base, off + at); }
        if (op != RT_OP_COPY_INIT && op != RT_OP_TAKE_INIT) me_emit_bl(k->m, k->t, "_swift_release");
        return true;
    }
    loc_address(k, DST, dst);
    if (op == RT_OP_DESTROY) mov(k, SRC, DST);
    else loc_address(k, SRC, src);
    return rt_emit_value_op(k->e, op, t, DST, SRC, k->env.kind == RT_ENV_NONE ? NULL : &k->env);
}

/* Moves (`owned`) or copies a value to uninitialized memory. */
static bool transfer(Thunk *k, const RtType *t, bool owned, Loc to, Loc from) {
    const RtLayout *l = layout(k, t);
    if (!l) return false;
    if (l->fixed && (l->pod || (owned && l->bitwise_takable))) { copy_bytes(k, to, from, l->size); return true; }
    return value_op(k, owned ? RT_OP_TAKE_INIT : RT_OP_COPY_INIT, t, to, from);
}

/* Uninitialized memory for any type. */
static bool temporary(Thunk *k, const RtType *t, Loc *out) {
    const RtLayout *l = layout(k, t);
    if (!l) return false;
    if (l->fixed) {
        if (l->align > 16) return rt_refuse(k->e, "thunk: alignment above 16");
        /* The metatype of a struct has no size, but one pointer where it stands for a type parameter. */
        bool meta = t->kind == RT_TY_METATYPE;
        *out = frame_loc(slot(k, meta ? 8 : l->size, meta ? 8 : l->align));
        return true;
    }
    if (!metadata(k, t)) return false;
    put(k, 0xF85F8000u | 0u << 5 | 9u);                 /* ldur x9, [x0, #-8] */
    load(k, 9, 9, 64);
    put(k, me_add_imm(9, 9, 15));
    put(k, 0x927CED29u);                                /* and x9, x9, #~15 */
    put(k, me_add_imm(10, 31, 0));
    put(k, 0xCB09014Au);                                /* sub x10, x10, x9 */
    put(k, me_add_imm(31, 10, 0));
    *out = (Loc){ true, slot(k, 8, 8), 0 };
    store(k, 10, SLOTS, out->slot);
    return true;
}

static bool convert(Thunk *k, const RtType *t, bool owned, Loc to, Form to_form, Loc from, Form from_form);

/* `fn` becomes a closure that has `fn`'s context and the generic arguments of this thunk. */
static bool wrap_function(Thunk *k, const RtType *t, bool owned, Loc to, Form to_form, Loc from, Form from_form) {
    if (t->async) return rt_refuse(k->e, "thunk: an async function value needs another convention");
    if (to_form.type->kind != RT_TY_FUNC || from_form.type->kind != RT_TY_FUNC)
        return rt_refuse(k->e, "thunk: function types that do not correspond");
    Pending *p = ARENA_ALLOC(k->e->arena, Pending);
    if (!closure_side(k, to_form, &p->outer) || !closure_side(k, from_form, &p->inner)) return false;
    size_t len = strlen(k->symbol) + 24u;
    char *name = ARENA_ALLOC_N(k->e->arena, char, len);
    snprintf(name, len, "%sTR%u", k->symbol, (*k->counter)++);
    p->symbol = name;
    p->type = t;
    p->env = k->env;
    p->env_words = k->env_words;
    p->next = *k->pending;
    *k->pending = p;

    uint32_t size = 32u + 8u * (uint32_t)k->env_words, off;
    int base;
    if (t->escaping) {
        size_t n = len + 8u;
        char *md = ARENA_ALLOC_N(k->e->arena, char, n);
        snprintf(md, n, "%s.box%zu", k->symbol, k->env_words);
        MeBuilder *m = k->m;
        int data = k->e->mod->secs.data_const;
        if (me_find_sym(m, md) < 0) {
            char *destroy = ARENA_ALLOC_N(k->e->arena, char, n + 1u);
            snprintf(destroy, n + 1u, "%sD", md);
            /* A heap object that has only a destroyer: kind 1024. */
            me_align(m, data, 3);
            me_def_here(m, md, data, false, false, false);
            me_emit_ptr(m, data, destroy);
            me_emit_u64(m, data, 0);
            me_emit_u64(m, data, 1024);
            me_emit_u64(m, data, 16);
            Pending *d = ARENA_ALLOC(k->e->arena, Pending);
            d->symbol = destroy;
            d->env_words = k->env_words;
            d->next = *k->pending;
            *k->pending = d;
        }
        if (!owned) {
            base = loc_base(k, from, 14, &off);
            load(k, 0, base, off + 8u);
            me_emit_bl(m, k->t, "_swift_retain");
        }
        me_emit_adr_sym(m, k->t, 0, md);
        put(k, me_add_imm(0, 0, 16));       /* after the destroyer and the value witnesses */
        me_emit_mov_imm64(m, k->t, 1, size);
        put(k, me_movz_x(2, 7));
        me_emit_bl(m, k->t, "_swift_allocObject");
        mov(k, 12, 0);
    } else {
        /* It cannot outlive this call. */
        add_to(k, 12, SLOTS, slot(k, size, 16));
        store(k, 31, 12, 0);
        store(k, 31, 12, 8);
        k->frame_escapes = true;
    }
    base = loc_base(k, from, 14, &off);
    load(k, 9, base, off);
    load(k, 10, base, off + 8u);
    store(k, 9, 12, 16);
    store(k, 10, 12, 24);
    for (size_t i = 0; i < k->env_words; i++) {
        load(k, 9, SLOTS, (uint32_t)k->env.offset + 8u * (uint32_t)i);
        store(k, 9, 12, 32u + 8u * (uint32_t)i);
    }
    me_emit_adr_sym(k->m, k->t, 13, name);
    base = loc_base(k, to, 15, &off);
    store(k, 13, base, off);
    store(k, 12, base, off + 8u);
    return true;
}

/* Initializes `to` with the value at `from` in another form. Consumes it if `owned`. A function that does not escape
 * needs no release afterwards. */
static bool convert(Thunk *k, const RtType *t, bool owned, Loc to, Form to_form, Loc from, Form from_form) {
    bool same;
    to_form = settle(to_form, t);
    from_form = settle(from_form, t);
    if (!same_form(k, to_form, from_form, t, &same)) return false;
    if (same) return transfer(k, t, owned, to, from);
    switch (t->kind) {
    case RT_TY_FUNC: return wrap_function(k, t, owned, to, to_form, from, from_form);
    case RT_TY_METATYPE: {
        if (!to_form.opaque && to_form.type->kind == RT_TY_METATYPE && conf_thin_metatype(to_form.type->result))
            return true;
        if (!metadata(k, t->result)) return false;
        uint32_t off;
        int base = loc_base(k, to, 15, &off);
        store(k, 0, base, off);
        return true;
    }
    case RT_TY_NOMINAL: {
        const RtType *some = t->args[0];
        if (some->kind != RT_TY_FUNC) return rt_refuse(k->e, "thunk: an optional needs another convention");
        uint32_t off;       /* `to` may be `from` */
        int base = loc_base(k, from, 14, &off);
        load(k, 9, base, off);
        size_t present = me_emit_cbnz_x_ph(k->m, k->t, 9);
        base = loc_base(k, to, 15, &off);
        store(k, 31, base, off);
        store(k, 31, base, off + 8u);
        size_t done = me_emit_b_ph(k->m, k->t);
        me_patch_cb(k->m, k->t, present, k->m->secs[k->t].len);
        if (!convert(k, some, owned, to, inner_form(to_form, to_form.type->args[0], some), from,
                     inner_form(from_form, from_form.type->args[0], some))) return false;
        me_patch_b(k->m, k->t, done, k->m->secs[k->t].len);
        return true;
    }
    case RT_TY_TUPLE: {
        const RtLayout *l = layout(k, t);
        if (!l) return false;
        if (!l->fixed) return rt_refuse(k->e, "thunk: a tuple of unknown layout needs another convention");
        for (size_t i = 0; i < t->nelems; i++) {
            const RtType *part = t->elems[i].type;
            if (part->kind == RT_TY_METATYPE) return rt_refuse(k->e, "thunk: a metatype in a tuple");
            if (!convert(k, part, owned, at_offset(to, l->offsets[i]),
                         inner_form(to_form, to_form.type->elems[i].type, part), at_offset(from, l->offsets[i]),
                         inner_form(from_form, from_form.type->elems[i].type, part))) return false;
        }
        return true;
    }
    default: return rt_refuse(k->e, "thunk: a value needs another convention");
    }
}

/* A function that does not escape has no owner. */
static bool no_owner(const RtType *t) {
    if (is_optional(t)) t = t->args[0];
    return t->kind == RT_TY_FUNC && t->convention == RT_FN_THICK && !t->escaping;
}

static bool add_cleanup(Thunk *k, const Value *v) {
    if (no_owner(v->type)) return true;
    const RtLayout *l = layout(k, v->type);
    if (!l) return false;
    if (!l->fixed || !l->pod) PUSH(k->e, k->cleanups, k->ncleanups, k->cap_cleanups, *v);
    return true;
}

static bool run_cleanups(Thunk *k) {
    for (size_t i = 0; i < k->ncleanups; i++)
        if (!value_op(k, RT_OP_DESTROY, k->cleanups[i].type, k->cleanups[i].at, k->cleanups[i].at)) return false;
    return true;
}

/* ---- The caller's side ---- */

static uint32_t direct_bytes(const ConfSlot *s) {
    uint32_t n = 0;
    for (size_t i = 0; i < s->nplaces; i++)
        if (s->places[i].unit.offset + s->places[i].unit.size > n) n = s->places[i].unit.offset + s->places[i].unit.size;
    return n;
}

/* Stores one incoming unit into the value at `to`. */
static void save_place(Thunk *k, const ConfPlace *p, Loc to) {
    uint32_t off;
    int reg = p->reg, base;
    if (p->where == CONF_ON_STACK) {
        uint32_t from = SAVED_BYTES + p->stack;
        reg = p->unit.fp ? 16 : 9;
        if (!p->unit.fp && p->unit.size == 16) {
            load(k, 9, 29, from);
            load(k, 10, 29, from + 8u);
        } else {
            access(k, false, p->unit.fp, reg, 29, from, p->unit.size);
        }
    }
    base = loc_base(k, to, 15, &off);
    move_unit(k, true, &p->unit, reg, base, off);
}

static uint32_t save_pointer(Thunk *k, const ConfPlace *p) {
    uint32_t at = slot(k, 8, 8);
    save_place(k, p, frame_loc(at));
    return at;
}

/* Gives everything that the caller passed a place in memory. */
static void save_arguments(Thunk *k) {
    const ConfAbi *a = &k->outer->abi;
    Arena *arena = k->e->arena;
    k->params = ARENA_ALLOC_N(arena, Loc, a->nparams + 1u);
    k->results = ARENA_ALLOC_N(arena, Loc, a->nresults + 1u);
    k->generics = ARENA_ALLOC_N(arena, Loc, a->ngenerics + 1u);
    if (a->context || a->coroutine) {
        k->context = slot(k, 8, 8);
        store(k, a->context ? 20 : 0, SLOTS, k->context);
    }
    for (size_t i = 0; i < a->nparams; i++) {
        const ConfSlot *s = &a->params[i];
        if (s->passing == CONF_PASS_ADDRESS) {
            k->params[i] = (Loc){ true, save_pointer(k, &s->places[0]), 0 };
            continue;
        }
        k->params[i] = frame_loc(slot(k, direct_bytes(s), 16));
        for (size_t u = 0; u < s->nplaces; u++) save_place(k, &s->places[u], k->params[i]);
    }
    for (size_t i = 0; i < a->ngenerics; i++)
        k->generics[i] = (Loc){ true, save_pointer(k, &a->generics[i].place), 0 };
    if (a->error_passing == CONF_ERR_ADDRESS) k->error = (Loc){ true, save_pointer(k, &a->error.places[0]), 0 };
    if (a->coroutine) return;
    k->home = a->buffered ? (Loc){ true, save_pointer(k, &a->buffer), 0 } : frame_loc(slot(k, a->direct_size, 16));
    for (size_t i = 0; i < a->nresults; i++) {
        const ConfSlot *s = &a->results[i];
        k->results[i] = s->formal_address ? (Loc){ true, save_pointer(k, &s->places[0]), 0 }
                                          : at_offset(k->home, s->offset);
    }
}

/* The leaves of a parameter or result of the caller as one value. */
static bool take(Thunk *k, const ConfSlot *slots, size_t n, const Loc *locs, size_t *at, Form f, bool is_inout,
                 const RtType *type, Value *out) {
    memset(out, 0, sizeof(*out));
    out->form = f;
    out->type = type;
    if (f.type->kind == RT_TY_TUPLE && !f.opaque && !is_inout) {
        out->nparts = f.type->nelems;
        out->parts = ARENA_ALLOC_N(k->e->arena, Value, out->nparts + 1u);
        if (type->kind != RT_TY_TUPLE || type->nelems != out->nparts)
            return rt_refuse(k->e, "thunk: tuple types that do not correspond");
        for (size_t i = 0; i < out->nparts; i++)
            if (!take(k, slots, n, locs, at, (Form){ f.side, f.type->elems[i].type, false }, false,
                      type->elems[i].type, &out->parts[i])) return false;
        return true;
    }
    if (*at >= n) return rt_refuse(k->e, "thunk: arguments that do not correspond");
    out->at = locs[*at];
    out->owned = slots[*at].owned;
    out->is_inout = is_inout;
    ++*at;
    return true;
}

/* A tuple in memory as separate elements. */
static bool split(Thunk *k, Value *v) {
    if (v->parts) return true;
    if (v->type->kind != RT_TY_TUPLE) return rt_refuse(k->e, "thunk: tuple types that do not correspond");
    const RtLayout *l = layout(k, v->type);
    if (!l) return false;
    if (!l->fixed) return rt_refuse(k->e, "thunk: a tuple of unknown layout is taken apart");
    Form f = settle(v->form, v->type);
    if (!f.opaque && (f.type->kind != RT_TY_TUPLE || f.type->nelems != v->type->nelems))
        return rt_refuse(k->e, "thunk: tuple types that do not correspond");
    if (f.opaque && thin_in_tuple(v->type)) return rt_refuse(k->e, "thunk: a metatype in a tuple");
    v->nparts = v->type->nelems;
    v->parts = ARENA_ALLOC_N(k->e->arena, Value, v->nparts + 1u);
    for (size_t i = 0; i < v->nparts; i++) {
        const RtType *t = v->type->elems[i].type;
        v->parts[i] = (Value){ .form = inner_form(f, f.opaque ? t : f.type->elems[i].type, t), .type = t,
                               .at = at_offset(v->at, l->offsets[i]), .owned = v->owned };
    }
    return true;
}

/* Initializes a tuple in memory from its elements. With `borrow` the elements keep their owners. */
static bool assemble(Thunk *k, Value *v, Loc to, Form f, const RtType *type, bool borrow) {
    f = settle(f, type);
    if (!v->parts) {
        if (!borrow) return convert(k, type, v->owned, to, f, v->at, v->form);
        const RtLayout *l = layout(k, type);
        if (!l) return false;
        copy_bytes(k, to, v->at, l->size);
        return !v->owned || add_cleanup(k, v);
    }
    if (f.opaque && thin_in_tuple(type)) return rt_refuse(k->e, "thunk: a metatype in a tuple");
    const RtLayout *l = layout(k, type);
    if (!l) return false;
    if (!l->fixed || type->kind != RT_TY_TUPLE || type->nelems != v->nparts ||
        (!f.opaque && f.type->kind != RT_TY_TUPLE))
        return rt_refuse(k->e, "thunk: a tuple of unknown layout is put together");
    for (size_t i = 0; i < v->nparts; i++) {
        const RtType *t = type->elems[i].type;
        if (t->kind == RT_TY_METATYPE) return rt_refuse(k->e, "thunk: a metatype in a tuple");
        if (!assemble(k, &v->parts[i], at_offset(to, l->offsets[i]),
                      inner_form(f, f.opaque ? t : f.type->elems[i].type, t), t, borrow)) return false;
    }
    return true;
}

/* All elements can lie in the tuple as they are, without another owner. */
static bool can_borrow(Thunk *k, const Value *v, Form f, const RtType *type, bool *yes) {
    f = settle(f, type);
    if (!v->parts) {
        const RtLayout *l = layout(k, type);
        if (!l || !same_form(k, v->form, f, type, yes)) return false;
        *yes = *yes && l->fixed && l->bitwise_takable;
        return true;
    }
    *yes = type->kind == RT_TY_TUPLE && type->nelems == v->nparts && (f.opaque || f.type->kind == RT_TY_TUPLE);
    for (size_t i = 0; *yes && i < v->nparts; i++) {
        const RtType *t = type->elems[i].type;
        if (!can_borrow(k, &v->parts[i], inner_form(f, f.opaque ? t : f.type->elems[i].type, t), t, yes)) return false;
    }
    return true;
}

/* ---- The callee's side ---- */

/* Makes `v` ready for the leaves of one parameter: args[i] says where leaf i is. */
static bool give(Thunk *k, Value *v, const Side *inner, Form want, bool is_inout, const RtType *inner_type, size_t *at,
                 Loc *args) {
    if (want.type->kind == RT_TY_TUPLE && !want.opaque && !is_inout) {
        if (!v->parts && vague(v->type)) v->type = inner_type;
        if (!split(k, v)) return false;
        if (v->nparts != want.type->nelems) return rt_refuse(k->e, "thunk: tuple types that do not correspond");
        for (size_t i = 0; i < v->nparts; i++)
            if (!give(k, &v->parts[i], inner, (Form){ want.side, want.type->elems[i].type, false }, false,
                      inner_type->elems[i].type, at, args)) return false;
        return true;
    }
    if (*at >= inner->abi.nparams) return rt_refuse(k->e, "thunk: arguments that do not correspond");
    const ConfSlot *s = &inner->abi.params[*at];
    Loc *arg = &args[(*at)++];
    const RtType *type = vague(v->type) ? inner_type : v->type;
    bool same;
    *arg = v->at;
    if (v->parts) {
        bool borrow = false;
        if (!s->owned && !can_borrow(k, v, want, type, &borrow)) return false;
        Value whole = { .form = want, .type = type, .owned = true };
        if (!temporary(k, type, &whole.at) || !assemble(k, v, whole.at, want, type, borrow)) return false;
        *arg = whole.at;
        k->frame_escapes = true;
        return borrow || s->owned || add_cleanup(k, &whole);
    }
    if (!same_form(k, v->form, want, type, &same)) return false;
    if (is_inout) {
        if (!same || !v->at.pointer || !v->is_inout) return rt_refuse(k->e, "thunk: inout of another convention");
        return true;
    }
    if (s->passing == CONF_PASS_NOTHING) return !v->owned || add_cleanup(k, v);
    Value now = *v;
    now.type = type;
    if (!same) {
        if (!temporary(k, type, &now.at) || !convert(k, type, v->owned, now.at, want, v->at, v->form)) return false;
        now.owned = !no_owner(type);
        now.form = want;
    }
    if (s->owned && !now.owned && !no_owner(type)) {
        Loc copy;
        if (!temporary(k, type, &copy) || !transfer(k, type, false, copy, now.at)) return false;
        now.at = copy;
    } else if (!s->owned && now.owned && !add_cleanup(k, &now)) {
        return false;
    }
    if (s->passing == CONF_PASS_ADDRESS && (!now.at.pointer || now.at.slot != v->at.slot)) k->frame_escapes = true;
    *arg = now.at;
    return true;
}

static unsigned optional_depth(const RtType *t) {
    unsigned n = 0;
    for (; is_optional(t); t = t->args[0]) n++;
    return n;
}

/* The result is `to`, but the callee returns what is inside of that optional. */
static bool needs_some(const RtType *to, const RtType *from) {
    return is_optional(to) && !conf_same_type(to, from) && optional_depth(to) > optional_depth(from);
}

/* Decides where leaf i of the callee's results goes (rets[i]) and what is left to do with it. `home` is where the
 * callee's direct results are stored. */
static bool receive(Thunk *k, Value *to, const Side *inner, Form have, const RtType *inner_type, size_t *at, Loc *rets,
                    Loc home) {
    if (!to->parts && needs_some(to->type, inner_type)) {
        Form f = settle(to->form, to->type);
        if (!f.opaque && !is_optional(f.type)) return rt_refuse(k->e, "thunk: optional types that do not correspond");
        const RtType *some = to->type->args[0];
        Value payload = { .form = inner_form(f, f.opaque ? some : f.type->args[0], some), .type = some, .at = to->at };
        if (!receive(k, &payload, inner, have, inner_type, at, rets, home)) return false;
        Move tag = { .to = to->at, .to_type = to->type };      /* `from` has no type: mark the case */
        PUSH(k->e, k->moves, k->nmoves, k->cap_moves, tag);
        return true;
    }
    if (have.type->kind == RT_TY_TUPLE && !have.opaque) {
        if (!to->parts && vague(to->type)) to->type = inner_type;
        if (!split(k, to)) return false;
        if (to->nparts != have.type->nelems) return rt_refuse(k->e, "thunk: tuple types that do not correspond");
        for (size_t i = 0; i < to->nparts; i++)
            if (!receive(k, &to->parts[i], inner, (Form){ have.side, have.type->elems[i].type, false },
                         inner_type->elems[i].type, at, rets, home)) return false;
        return true;
    }
    if (*at >= inner->abi.nresults) return rt_refuse(k->e, "thunk: results that do not correspond");
    const ConfSlot *s = &inner->abi.results[*at];
    Loc *ret = &rets[(*at)++];
    const RtType *type = vague(to->type) ? inner_type : to->type;
    bool same = false;
    if (!to->parts && !same_form(k, to->form, have, type, &same)) return false;
    if (!s->formal_address) *ret = at_offset(home, s->offset);
    else if (same) *ret = to->at;
    else if (!temporary(k, type, ret)) return false;
    if (same && ret->pointer == to->at.pointer && ret->slot == to->at.slot && ret->offset == to->at.offset) return true;
    Move m = { .from = { .form = have, .type = type, .at = *ret, .owned = true }, .to = to->at, .to_form = to->form,
               .to_type = type };
    if (!to->parts) {
        PUSH(k->e, k->moves, k->nmoves, k->cap_moves, m);
        return true;
    }
    /* One tuple from the callee, separate elements for the caller. */
    if (!split(k, &m.from)) return false;
    if (m.from.nparts != to->nparts) return rt_refuse(k->e, "thunk: tuple types that do not correspond");
    for (size_t i = 0; i < to->nparts; i++) {
        Value *part = &to->parts[i];
        if (part->parts) return rt_refuse(k->e, "thunk: a tuple in a tuple of unknown elements");
        Move one = { .from = m.from.parts[i], .to = part->at, .to_form = part->form, .to_type = part->type };
        PUSH(k->e, k->moves, k->nmoves, k->cap_moves, one);
    }
    return true;
}

/* Marks the optional at `at` as having a value. The payload is already there. */
static bool mark_some(Thunk *k, const RtType *t, Loc at) {
    const RtLayout *whole = layout(k, t), *some = layout(k, t->args[0]);
    if (!whole || !some) return false;
    if (whole->fixed && some->fixed) {
        uint32_t off;
        int base = loc_base(k, at, 15, &off);
        for (uint32_t i = some->size; i < whole->size; i++) access(k, true, false, 31, base, off + i, 1);
        return true;
    }
    if (!metadata(k, t)) return false;
    mov(k, 2, 0);
    loc_address(k, 0, at);
    put(k, me_movz_w(1, 0));
    value_witness(k, 2, 104);
    return true;
}

static bool run_moves(Thunk *k) {
    for (size_t i = 0; i < k->nmoves; i++) {
        Move *m = &k->moves[i];
        if (!(m->from.type ? convert(k, m->from.type, true, m->to, m->to_form, m->from.at, m->from.form)
                           : mark_some(k, m->to_type, m->to))) return false;
    }
    return true;
}

/* Loads one outgoing unit of the value at `from`. */
static void load_place(Thunk *k, const ConfPlace *p, Loc from, bool address) {
    uint32_t off;
    int reg = p->where != CONF_ON_STACK ? p->reg : p->unit.fp ? 16 : 9;
    if (address) {
        loc_address(k, reg, from);
    } else {
        int base = loc_base(k, from, 15, &off);
        move_unit(k, false, &p->unit, reg, base, off);
    }
    if (p->where != CONF_ON_STACK) return;
    if (!p->unit.fp && p->unit.size == 16) {
        store(k, 9, 31, p->stack);
        store(k, 10, 31, p->stack + 8u);
    } else {
        access(k, true, p->unit.fp, reg, 31, p->stack, p->unit.size);
    }
}

/* The stack first, because it needs scratch registers. */
static void load_slot(Thunk *k, const ConfSlot *s, Loc from, bool stack) {
    for (size_t i = 0; i < s->nplaces; i++)
        if ((s->places[i].where == CONF_ON_STACK) == stack)
            load_place(k, &s->places[i], from, s->passing == CONF_PASS_ADDRESS);
}

static void mask_isa(Thunk *k, int reg) {
    cg_emit_got_load_x(k->m, k->t, 17, "_swift_isaMask");
    load(k, 17, 17, 0);
    put(k, 0x8A110000u | (uint32_t)reg << 5 | (uint32_t)reg);
}

/* The metadata of the object whose method is called, into x`reg`. */
static void load_class(Thunk *k, const Callee *callee, Loc self, int reg) {
    uint32_t off;
    int base = loc_base(k, self, reg, &off);
    load(k, reg, base, off);
    if (callee->metatype) return;
    load(k, reg, reg, 0);
    if (callee->masked) mask_isa(k, reg);
}

/* Stores the function's address in callee->slot if it is not a symbol. */
static void find_callee(Thunk *k, Callee *callee, Loc self) {
    if (callee->kind == CALL_SYMBOL || callee->kind == CALL_CLOSURE) return;
    callee->slot = slot(k, 8, 8);
    if (callee->kind == CALL_VTABLE) {
        load_class(k, callee, self, 9);
        load(k, 9, 9, callee->offset);
        store(k, 9, SLOTS, callee->slot);
        return;
    }
    load_class(k, callee, self, 0);
    cg_emit_got_load_x(k->m, k->t, 1, callee->symbol);
    cg_emit_got_load_x(k->m, k->t, 2, callee->cls);
    me_emit_bl(k->m, k->t, "_swift_lookUpClassMethod");
    store(k, 0, SLOTS, callee->slot);
}

/* Metadata and tables that the callee wants, into slots. */
static bool prepare_generics(Thunk *k, const Side *inner, Loc *out) {
    for (size_t i = 0; i < inner->abi.ngenerics; i++) {
        const ConfGenericArg *g = &inner->abi.generics[i];
        const RtType *t = actual(k, (Form){ inner, g->type, false });
        bool ok = g->kind == CONF_G_METADATA || g->kind == CONF_G_SELF_VALUE ? metadata(k, t)
                : g->kind == CONF_G_TABLE ? table(k, t, g->proto)
                                          : rt_refuse(k->e, "thunk: the callee is a witness itself");
        if (!ok) return false;
        out[i] = (Loc){ true, slot(k, 8, 8), 0 };
        store(k, 0, SLOTS, out[i].slot);
    }
    return true;
}

/* After an error: x21 is the box, or 1 with the error at `from`. */
static bool forward_error(Thunk *k, const Side *inner, const RtType *type, Loc from) {
    const ConfAbi *out = &k->outer->abi, *in = &inner->abi;
    if (in->error_passing == CONF_ERR_ANY) {
        if (out->error_passing == CONF_ERR_ANY) return true;
        if (out->error_passing != CONF_ERR_ADDRESS) return rt_refuse(k->e, "thunk: an untyped error for a typed one");
        uint32_t off;
        int base = loc_base(k, k->error, 15, &off);
        store(k, 21, base, off);
        put(k, me_movz_x(21, 1));
        return true;
    }
    if (out->error_passing == CONF_ERR_ANY) {
        const RtDecl *error = rt_std_decl(k->e, "Error");
        if (!error) return rt_refuse(k->e, "thunk: the protocol of errors is not described");
        const RtLayout *l = layout(k, type);
        if (!l) return false;
        const bool plain = l->fixed && l->pod;
        uint32_t md = slot(k, 8, 8), value = slot(k, 8, 8), wt = plain ? 0 : slot(k, 8, 8);
        if (!metadata(k, type)) return false;
        store(k, 0, SLOTS, md);
        if (!table(k, type, error)) return false;
        size_t box = 0, done = 0;
        if (!plain) {   /* an error that is or holds an NSError becomes that object, and no box */
            store(k, 0, SLOTS, wt);
            mov(k, 2, 0);
            load(k, 1, SLOTS, md);
            loc_address(k, 0, from);
            me_emit_bl(k->m, k->t, "_$ss24_getErrorEmbeddedNSErroryyXlSgxs0B0RzlF");
            mov(k, 21, 0);
            box = me_emit_cbz_x_ph(k->m, k->t, 0);
            if (!value_op(k, RT_OP_DESTROY, type, from, from)) return false;
            done = me_emit_b_ph(k->m, k->t);
            me_patch_cb(k->m, k->t, box, k->m->secs[k->t].len);
            load(k, 0, SLOTS, wt);
        }
        mov(k, 1, 0);
        load(k, 0, SLOTS, md);
        put(k, me_movz_x(2, 0));
        put(k, me_movz_x(3, 0));
        me_emit_bl(k->m, k->t, "_swift_allocError");
        mov(k, 21, 0);
        store(k, 1, SLOTS, value);
        if (!transfer(k, type, true, (Loc){ true, value, 0 }, from)) return false;
        if (!plain) me_patch_b(k->m, k->t, done, k->m->secs[k->t].len);
        return true;
    }
    if (out->error_passing == CONF_ERR_ADDRESS && !(from.pointer && from.slot == k->error.slot))
        return transfer(k, type, true, k->error, from);
    return true;        /* DIRECT: loaded at the end */
}

/* Calls `callee` with the caller's arguments and returns its results. `fn` is the common function type of a closure;
 * for witnesses it is NULL and the types follow from both sides. */
static bool forward(Thunk *k, const Side *inner, Callee callee, const RtType *fn) {
    const ConfSignature *os = &k->outer->sig, *is = &inner->sig;
    const ConfAbi *oa = &k->outer->abi, *ia = &inner->abi;
    Arena *arena = k->e->arena;
    if (os->nparams != is->nparams) return rt_refuse(k->e, "thunk: another number of parameters");
    if (oa->coroutine != ia->coroutine) return rt_refuse(k->e, "thunk: a coroutine for a function");
    if (oa->async || ia->async) return rt_refuse(k->e, "thunk: async");
    if (ia->error_passing != CONF_ERR_NONE && oa->error_passing == CONF_ERR_NONE)
        return rt_refuse(k->e, "thunk: the callee throws and the caller does not expect it");

    /* Arguments. */
    Loc *args = ARENA_ALLOC_N(arena, Loc, ia->nparams + 1u);
    size_t from = 0, to = 0;
    for (size_t i = 0; i < os->nparams; i++) {
        const RtElem *op = &os->params[i], *ip = &is->params[i];
        bool out_inout = op->ownership == RT_OWN_INOUT, in_inout = ip->ownership == RT_OWN_INOUT;
        if (op->variadic != ip->variadic) return rt_refuse(k->e, "thunk: variadic for another parameter");
        Form of = { k->outer, op->type, os->opaque }, inf = { inner, ip->type, is->opaque };
        if (op->variadic) {     /* an array, for both */
            of.type = inf.type = oa->params[from].type;
            of.opaque = inf.opaque = false;
        }
        const RtType *ot = fn && !op->variadic ? fn->elems[i].type : actual(k, of);
        const RtType *it = fn && !op->variadic ? ot : actual(k, inf);
        Value v;
        if (!take(k, oa->params, oa->nparams, k->params, &from, of, out_inout, ot, &v) ||
            !give(k, &v, inner, inf, in_inout, it, &to, args)) return false;
    }
    if (os->self_kind != CONF_SELF_NONE) {
        size_t last = oa->nparams - 1u;
        const ConfSlot *s = &oa->params[last];
        Value v = { .form = { k->outer, s->type, false }, .at = k->params[last], .owned = s->owned,
                    .is_inout = s->is_inout };
        v.type = actual(k, v.form);
        if (is->self_kind == CONF_SELF_NONE) {
            if (v.owned && !add_cleanup(k, &v)) return false;
        } else {
            const ConfSlot *w = &ia->params[ia->nparams - 1u];
            Form f = { inner, w->type, false };
            if ((os->self_kind == CONF_SELF_METATYPE) != (is->self_kind == CONF_SELF_METATYPE))
                return rt_refuse(k->e, "thunk: a static member for an instance member");
            if (!give(k, &v, inner, f, w->is_inout, actual(k, f), &to, args)) return false;
        }
    } else if (is->self_kind != CONF_SELF_NONE) {
        return rt_refuse(k->e, "thunk: no self for a method");
    }
    if (to != ia->nparams) return rt_refuse(k->e, "thunk: arguments that do not correspond");

    /* Places for the results. */
    Loc *rets = ARENA_ALLOC_N(arena, Loc, ia->nresults + 1u);
    Loc home = { 0 }, error = { 0 };
    const RtType *error_type = NULL;
    if (ia->coroutine) {
        bool same;
        Form a = { k->outer, os->yields, false }, b = { inner, is->yields, false };
        if (!same_results(oa, ia) || !same_form(k, a, b, actual(k, b), &same)) {
            return rt_refuse(k->e, "thunk: a coroutine yields with another convention");
        }
        if (!same || k->ncleanups || k->frame_escapes || oa->error_passing != CONF_ERR_NONE)
            return rt_refuse(k->e, "thunk: a coroutine needs its arguments after this call");
    } else {
        static const RtType kVoid = { .kind = RT_TY_TUPLE };
        Form a = { k->outer, os->result ? os->result : &kVoid, os->opaque };
        Form b = { inner, is->result ? is->result : &kVoid, is->opaque };
        const RtType *ot = fn ? (fn->result ? fn->result : &kVoid) : actual(k, a), *it = fn ? ot : actual(k, b);
        Value result;
        size_t r = 0, w = 0;
        home = same_results(oa, ia) ? k->home : frame_loc(slot(k, ia->direct_size, 16));
        if (!take(k, oa->results, oa->nresults, k->results, &r, a, false, ot, &result) ||
            !receive(k, &result, inner, b, it, &w, rets, home)) return false;
        if (w != ia->nresults) return rt_refuse(k->e, "thunk: results that do not correspond");
    }
    if (ia->error_passing >= CONF_ERR_DIRECT) {
        error_type = fn ? fn->error : actual(k, (Form){ inner, is->error, is->opaque });
        const RtType *wanted = os->error ? (fn ? fn->error : actual(k, (Form){ k->outer, os->error, false })) : NULL;
        if (wanted && !vague(wanted) && !conf_same_type(wanted, error_type))
            return rt_refuse(k->e, "thunk: another type of error");
        if (ia->error_passing == CONF_ERR_ADDRESS && oa->error_passing == CONF_ERR_ADDRESS) error = k->error;
        else if (!temporary(k, error_type, &error)) return false;
    }

    /* The call. */
    Loc *generics = ARENA_ALLOC_N(arena, Loc, ia->ngenerics + 1u);
    if (!prepare_generics(k, inner, generics)) return false;
    find_callee(k, &callee, args[ia->nparams ? ia->nparams - 1u : 0]);
    if (ia->stack_bytes) {
        me_emit_mov_imm64(k->m, k->t, 9, ia->stack_bytes);
        put(k, 0xCB2963FFu);        /* sub sp, sp, x9 */
    }
    for (int stack = 1; stack >= 0; stack--) {
        for (size_t i = 0; i < ia->nparams; i++) load_slot(k, &ia->params[i], args[i], stack);
        for (size_t i = 0; !ia->coroutine && i < ia->nresults; i++)
            if (ia->results[i].formal_address) load_slot(k, &ia->results[i], rets[i], stack);
        for (size_t i = 0; i < ia->ngenerics; i++)
            if ((ia->generics[i].place.where == CONF_ON_STACK) == stack)
                load_place(k, &ia->generics[i].place, generics[i], true);
        if (ia->error_passing == CONF_ERR_ADDRESS) load_slot(k, &ia->error, error, stack);
    }
    if (ia->buffered) loc_address(k, ia->buffer.reg, home);
    if (ia->coroutine) load(k, 0, SLOTS, k->context);
    if (callee.kind == CALL_SYMBOL) {
        me_emit_bl(k->m, k->t, callee.symbol);
    } else {
        load(k, 16, SLOTS, callee.slot);
        if (callee.kind == CALL_CLOSURE) load(k, 20, SLOTS, callee.slot + 8u);
        put(k, 0xD63F0200u);        /* blr x16 */
    }
    if (ia->stack_bytes) {
        me_emit_mov_imm64(k->m, k->t, 9, ia->stack_bytes);
        put(k, 0x8B2963FFu);        /* add sp, sp, x9 */
    }
    if (ia->coroutine) { leave_frame(k); return true; }

    size_t threw = 0;
    if (ia->error_passing != CONF_ERR_NONE) threw = me_emit_cbnz_x_ph(k->m, k->t, 21);
    for (size_t i = 0; i < ia->nreturned; i++) save_place(k, &ia->returned[i], home);
    if (!run_moves(k) || !run_cleanups(k)) return false;
    for (size_t i = 0; i < oa->nreturned; i++) load_place(k, &oa->returned[i], k->home, false);
    leave_frame(k);
    if (ia->error_passing == CONF_ERR_NONE) return true;

    me_patch_cb(k->m, k->t, threw, k->m->secs[k->t].len);
    if (ia->error_passing == CONF_ERR_DIRECT)
        for (size_t i = 0; i < ia->error.nplaces; i++) save_place(k, &ia->error.places[i], error);
    if (!forward_error(k, inner, error_type, error) || !run_cleanups(k)) return false;
    if (oa->error_passing == CONF_ERR_DIRECT)
        for (size_t i = 0; i < oa->error.nplaces; i++) load_place(k, &oa->error.places[i], error, false);
    leave_frame(k);
    return true;
}

/* ---- Closures ---- */

static void emit_box_destroyer(RtEmit *e, const Pending *p) {
    Thunk k = { .e = e, .m = &e->mod->me, .t = e->mod->secs.text, .symbol = p->symbol };
    begin_function(&k);
    put(&k, 0xA9BE7BFDu);       /* stp x29, x30, [sp, #-32]! */
    store(&k, 20, 31, 16);
    put(&k, me_add_imm(29, 31, 0));
    load(&k, 0, 20, 24);
    me_emit_bl(k.m, k.t, "_swift_release");
    mov(&k, 0, 20);
    me_emit_mov_imm64(k.m, k.t, 1, 32u + 8u * p->env_words);
    put(&k, me_movz_x(2, 7));
    me_emit_bl(k.m, k.t, "_swift_deallocObject");
    load(&k, 20, 31, 16);
    put(&k, 0xA8C27BFDu);       /* ldp x29, x30, [sp], #32 */
    put(&k, 0xD65F03C0u);
}

/* The functions that wrapped closures need, and those that these need. */
static bool emit_pending(RtEmit *e, Pending *list, unsigned *counter) {
    while (list) {
        Pending *p = list;
        list = p->next;
        if (!p->type) { emit_box_destroyer(e, p); continue; }
        Thunk k = { .e = e, .m = &e->mod->me, .t = e->mod->secs.text, .symbol = p->symbol, .outer = &p->outer,
                    .pending = &list, .counter = counter };
        begin_function(&k);
        open_frame(&k);
        save_arguments(&k);
        load(&k, 11, SLOTS, k.context);
        Callee callee = { .kind = CALL_CLOSURE, .slot = slot(&k, 16, 16) };
        load(&k, 9, 11, 16);
        load(&k, 10, 11, 24);
        store(&k, 9, SLOTS, callee.slot);
        store(&k, 10, SLOTS, callee.slot + 8u);
        k.env = p->env;
        k.env_words = p->env_words;
        k.env.offset = (int32_t)slot(&k, 8u * (uint32_t)p->env_words, 8);
        for (size_t i = 0; i < p->env_words; i++) {
            load(&k, 9, 11, 32u + 8u * (uint32_t)i);
            store(&k, 9, SLOTS, (uint32_t)k.env.offset + 8u * (uint32_t)i);
        }
        if (!forward(&k, &p->inner, callee, p->type)) return false;
        finish_frame(&k);
    }
    return me_ok(&e->mod->me);
}

/* ---- Generic arguments of a witness ---- */

static size_t param_count(const RtGenericSig *sig) {
    size_t n = 0;
    for (size_t i = 0; sig && i < sig->ndepths; i++) n += sig->params_per_depth[i];
    return n;
}

static const RtType *param(RtEmit *e, unsigned depth, unsigned index) {
    RtType *t = ARENA_ALLOC(e->arena, RtType);
    t->kind = RT_TY_PARAM;
    t->depth = depth;
    t->index = index;
    return t;
}

/* Parameters and requirements that the merged signature of a thunk cannot hold. */
static bool is_special(const RtGenericSig *sig) {
    if (!sig) return false;
    if (sig->params) return true;
    for (size_t i = 0; i < sig->nreqs; i++)
        if (sig->reqs[i].kind == RT_REQ_SAME_SHAPE || sig->reqs[i].kind == RT_REQ_INVERSE) return true;
    return false;
}

/* The parameter has metadata of its own: no requirement makes it equal to something else. */
static bool is_key(const RtGenericSig *sig, const RtType *p) {
    for (size_t i = 0; i < sig->nreqs; i++)
        if (sig->reqs[i].kind == RT_REQ_SAME_TYPE && conf_same_type(sig->reqs[i].subject, p)) return false;
    return true;
}

/* What the parameters of a requirement mean in its thunk: Self is the conforming type, the member's own parameters
 * follow those of the conformance. */
static void requirement_arguments(RtEmit *e, const ConfConformance *c, Side *s) {
    const RtGenericSig *sig = s->sig.sig;
    unsigned base = c->sig && param_count(c->sig) ? (unsigned)c->sig->ndepths : 0;
    size_t n = param_count(sig), at = 0;
    const RtType **args = ARENA_ALLOC_N(e->arena, const RtType *, n + 1u);
    for (unsigned d = 0; d < sig->ndepths; d++)
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++)
            args[at++] = d ? param(e, base + d - 1u, i) : i ? param(e, d, i) : c->type;
    if (!n) args[0] = c->type;
    s->args = args;
    s->nargs = n;
}

static size_t own_generics(const Side *outer) { return outer->abi.ngenerics - 2u; }

/* The generic arguments of the conformance and of the requirement, where rt_emit_metadata finds them. */
static bool make_environment(Thunk *k) {
    const ConfConformance *c = k->c;
    const Side *o = k->outer;
    size_t nc = param_count(c->sig), own = own_generics(o);
    Loc self_md = k->generics[o->abi.ngenerics - 2u], self_table = k->generics[o->abi.ngenerics - 1u];
    if (!nc && !own) return true;
    if (is_special(c->sig) || is_special(c->type ? &c->type->decl->sig : NULL) || is_special(o->sig.sig))
        return rt_refuse(k->e, "thunk: a parameter pack, a value parameter or a suppressed constraint");
    RtEnv type_env = { .sig = &c->type->decl->sig, .kind = RT_ENV_METADATA, .reg = SLOTS,
                       .offset = (int32_t)self_md.slot, .decl = c->type->decl };
    if (!own && !c->nconditions) {
        k->env = type_env;
        k->env_words = 1;
        return true;
    }
    /* One signature: that of the conformance, then the requirement's own part. */
    const RtGenericSig *rs = o->sig.sig;
    size_t depths = nc ? c->sig->ndepths : 0, more = rs->ndepths - 1u, nreqs = nc ? c->sig->nreqs : 0, first = nreqs;
    RtGenericSig *sig = ARENA_ALLOC(k->e->arena, RtGenericSig);
    unsigned *per = ARENA_ALLOC_N(k->e->arena, unsigned, depths + more + 1u);
    RtRequirement *reqs = ARENA_ALLOC_N(k->e->arena, RtRequirement, nreqs + rs->nreqs + 1u);
    if (nc) {
        memcpy(per, c->sig->params_per_depth, depths * sizeof(*per));
        if (nreqs) memcpy(reqs, c->sig->reqs, nreqs * sizeof(*reqs));
    }
    for (size_t i = 0; i < more; i++) per[depths + i] = rs->params_per_depth[i + 1u];
    for (size_t i = 0; i < rs->nreqs; i++) {
        const RtType *root = rs->reqs[i].subject;
        while (root->kind == RT_TY_ASSOC) root = root->result;
        if (!root->depth) continue;
        RtRequirement r = rs->reqs[i];
        r.subject = actual(k, (Form){ o, r.subject, false });
        if (r.type) r.type = actual(k, (Form){ o, r.type, false });
        reqs[nreqs++] = r;
    }
    *sig = (RtGenericSig){ .params_per_depth = per, .ndepths = depths + more, .reqs = reqs, .nreqs = nreqs };

    size_t words = own;
    for (unsigned d = 0; d < depths; d++)
        for (unsigned i = 0; i < per[d]; i++) words += is_key(c->sig, param(k->e, d, i));
    for (size_t i = 0; i < first; i++) words += reqs[i].kind == RT_REQ_CONFORMS && conf_has_table(reqs[i].proto);
    uint32_t base = slot(k, 8u * (uint32_t)words, 8), at = base;
    for (unsigned d = 0; d < depths; d++) {
        for (unsigned i = 0; i < per[d]; i++) {
            const RtType *p = param(k->e, d, i);
            if (!is_key(c->sig, p)) continue;
            if (!rt_emit_metadata(k->e, p, &type_env, 0)) return false;
            store(k, 0, SLOTS, at);
            at += 8;
        }
    }
    for (int tables = 0; tables < 2; tables++) {
        for (size_t i = 0; tables && i < first; i++) {
            if (reqs[i].kind != RT_REQ_CONFORMS || !conf_has_table(reqs[i].proto)) continue;
            /* The tables of the conditions are in front of the witness table. */
            uint32_t index = 0;
            bool condition = false;
            for (size_t j = 0; j < c->nconditions && !condition; j++) {
                const RtRequirement *r = &c->conditions[j];
                if (r->kind != RT_REQ_CONFORMS || !conf_has_table(r->proto)) continue;
                index++;
                condition = r->proto == reqs[i].proto && conf_same_type(r->subject, reqs[i].subject);
            }
            if (condition) {
                load(k, 9, SLOTS, self_table.slot);
                if (index > 512) return rt_refuse(k->e, "thunk: too many conditions");
                put(k, me_sub_imm(9, 9, 8u * index));
                load(k, 0, 9, 0);
            } else if (!rt_emit_witness_table(k->e, reqs[i].subject, reqs[i].proto, &type_env)) {
                return false;
            }
            store(k, 0, SLOTS, at);
            at += 8;
        }
        for (size_t i = 0; i < own; i++) {
            if ((o->abi.generics[i].kind == CONF_G_TABLE) != (tables != 0)) continue;
            load(k, 9, SLOTS, k->generics[i].slot);
            store(k, 9, SLOTS, at);
            at += 8;
        }
    }
    k->env = (RtEnv){ .sig = sig, .kind = RT_ENV_FRAME, .reg = SLOTS, .offset = (int32_t)base };
    k->env_words = words;
    return true;
}

/* ---- Classes ---- */

/* First byte after what the class adds to its metadata, or 0 if it cannot be known here. */
static uint32_t class_end(const RtDecl *d);

static uint32_t class_start(const RtDecl *d) {
    if (d->origin == RT_ORIGIN_OBJC || d->resilient || d->origin == RT_ORIGIN_EXTERNAL) return 0;
    if (!d->superclass) return 80;
    if (d->superclass->kind != RT_TY_NOMINAL) return 0;
    return d->superclass->decl->origin == RT_ORIGIN_OBJC ? 80 : class_end(d->superclass->decl);
}

/* Generic arguments, field offsets, then the new methods. */
static uint32_t class_methods(const RtDecl *d) {
    uint32_t at = class_start(d);
    return at ? at + 8u * (uint32_t)(rt_key_arguments(&d->sig) + d->nfields) : 0;
}

static bool new_entry(const RtMethod *m) { return !m->introduced_by && !m->dynamic; }

static uint32_t class_end(const RtDecl *d) {
    uint32_t at = class_methods(d);
    for (size_t i = 0; at && i < d->nmethods; i++) at += new_entry(&d->methods[i]) ? 8u : 0;
    return at;
}

static bool class_callee(Thunk *k, const ConfWitness *w, bool metatype, Callee *out) {
    const RtMethod *m = w->method;
    if (!m) return rt_refuse(k->e, "thunk: no method for a vtable call");
    if (m->dynamic || !m->descriptor) return rt_refuse(k->e, "thunk: a method without a vtable entry");
    /* The class that has the entry. */
    const RtDecl *d = m->introduced_by ? m->introduced_by : NULL;
    for (const RtType *t = k->c->type; !d && t && t->kind == RT_TY_NOMINAL; t = t->decl->superclass)
        if (t->decl->nmethods && m >= t->decl->methods && m < t->decl->methods + t->decl->nmethods) d = t->decl;
    if (!d) return rt_refuse(k->e, "thunk: the class of a method is not known");
    memset(out, 0, sizeof(*out));
    out->metatype = metatype;
    out->masked = !conf_native_class(k->c->type);
    uint32_t at = class_methods(d);
    for (size_t i = 0; at && i < d->nmethods; i++) {
        const RtMethod *x = &d->methods[i];
        if (!new_entry(x)) continue;
        if (x->descriptor && strcmp(x->descriptor, m->descriptor) == 0) {
            out->kind = CALL_VTABLE;
            out->offset = at;
            return true;
        }
        at += 8;
    }
    if (class_start(d)) return rt_refuse(k->e, "thunk: a class does not have the method %s", m->descriptor);
    out->kind = CALL_LOOKUP;
    out->symbol = m->descriptor;
    out->cls = rt_symbol(k->e, d, RT_SYM_DESCRIPTOR);
    return out->cls != NULL;
}

/* ---- Thunks that only move self ---- */

/* The value travels alike. A pointer is a pointer, whatever the reason. */
static bool same_param(const ConfSlot *a, const ConfSlot *b) {
    if (a->passing != b->passing || a->is_inout != b->is_inout || a->owned != b->owned || a->nplaces != b->nplaces)
        return false;
    for (size_t i = 0; i < a->nplaces; i++)
        if (!same_place(&a->places[i], &b->places[i])) return false;
    return true;
}

static bool in_x8(const ConfAbi *a) {
    if (a->buffered) return a->nresults == 1;       /* several may lie differently in the caller's tuple */
    size_t n = 0;
    for (size_t i = 0; i < a->nresults; i++)
        if (a->results[i].passing != CONF_PASS_NOTHING) n++;
    return n == 1 && !a->nreturned && a->results[0].formal_address && a->results[0].places[0].reg == 8;
}

/* Sets `done` if the thunk was written. False only after a refusal. */
static bool try_short(Thunk *k, const Side *inner, const Callee *callee, bool *done) {
    const ConfSignature *os = &k->outer->sig, *is = &inner->sig;
    const ConfAbi *oa = &k->outer->abi, *ia = &inner->abi;
    *done = false;
    if (callee->kind == CALL_LOOKUP || oa->async || ia->async || oa->coroutine != ia->coroutine ||
        os->nparams != is->nparams) return true;
    size_t no = oa->nparams - (os->self_kind != CONF_SELF_NONE), ni = ia->nparams - (is->self_kind != CONF_SELF_NONE);
    if (no != ni) return true;
    for (size_t i = 0; i < no; i++) {
        if (!same_param(&oa->params[i], &ia->params[i])) return true;
    }
    bool same;
    for (size_t i = 0; i < os->nparams; i++) {
        if (os->params[i].variadic != is->params[i].variadic) return true;
        if (os->params[i].variadic) continue;
        Form a = { k->outer, os->params[i].type, false }, b = { inner, is->params[i].type, false };
        const RtType *t = actual(k, a);
        if (!same_form(k, a, b, vague(t) ? actual(k, b) : t, &same)) return false;
        if (!same) return true;
    }
    static const RtType kVoid = { .kind = RT_TY_TUPLE };
    const RtType *or = oa->coroutine ? os->yields : os->result, *ir = ia->coroutine ? is->yields : is->result;
    Form a = { k->outer, or ? or : &kVoid, false }, b = { inner, ir ? ir : &kVoid, false };
    const RtType *ot = actual(k, a), *it = actual(k, b);
    bool x8 = !oa->coroutine && in_x8(oa) && in_x8(ia);
    if (!x8 && !same_results(oa, ia)) return true;
    if (needs_some(ot, it)) return true;
    if (!same_form(k, a, b, vague(ot) ? it : ot, &same)) return false;
    if (!same) return true;
    if (ia->error_passing != CONF_ERR_NONE &&
        (ia->error_passing != oa->error_passing ||
         (ia->error_passing != CONF_ERR_ANY && !same_slot(&oa->error, &ia->error)))) return true;
    if (ia->stack_bytes > oa->stack_bytes) return true;

    /* Generic arguments: only those that are already in place. */
    for (size_t i = 0; i < ia->ngenerics; i++) {
        const ConfGenericArg *g = &ia->generics[i];
        const RtType *t = actual(k, (Form){ inner, g->type, false });
        bool found = false;
        for (size_t j = 0; j < oa->ngenerics && !found; j++) {
            const ConfGenericArg *h = &oa->generics[j];
            bool is_table = h->kind == CONF_G_TABLE || h->kind == CONF_G_WITNESS_TABLE;
            if (!same_place(&g->place, &h->place) || is_table != (g->kind == CONF_G_TABLE)) continue;
            const RtDecl *proto = h->kind == CONF_G_WITNESS_TABLE ? k->c->proto->decl : h->proto;
            found = conf_same_type(t, actual(k, (Form){ k->outer, h->type, false })) && (!is_table || proto == g->proto);
        }
        if (!found) return true;
    }

    /* self */
    enum { KEEP, LOAD, UNITS } self = KEEP;
    const ConfSlot *s = os->self_kind != CONF_SELF_NONE ? &oa->params[oa->nparams - 1u] : NULL;
    const ConfSlot *w = is->self_kind != CONF_SELF_NONE ? &ia->params[ia->nparams - 1u] : NULL;
    if (s && s->owned) return true;
    if (w && w->passing != CONF_PASS_NOTHING) {
        if (!s || w->owned || !oa->self ||
            (os->self_kind == CONF_SELF_METATYPE) != (is->self_kind == CONF_SELF_METATYPE)) return true;
        if (w->is_inout && !s->is_inout) return true;
        if (s->passing == CONF_PASS_DIRECT) {
            if (w->passing != CONF_PASS_DIRECT || !ia->self) return true;
        } else if (w->passing == CONF_PASS_DIRECT) {
            self = ia->self ? LOAD : UNITS;
            for (size_t i = 0; i < w->nplaces; i++) if (w->places[i].where == CONF_ON_STACK) return true;
        } else if (!ia->self) {
            return true;
        }
    }
    bool frame = self == LOAD;
    if (frame && ia->stack_bytes) return true;
    if (callee->kind == CALL_CLOSURE) return true;

    begin_function(k);
    if (frame) {
        put(k, 0xA9BE7BFDu);    /* stp x29, x30, [sp, #-32]! */
        store(k, 20, 31, 16);
        put(k, me_add_imm(29, 31, 0));
        load(k, 20, 20, 0);
    } else if (self == UNITS) {
        for (size_t i = 0; i < w->nplaces; i++) move_unit(k, false, &w->places[i].unit, w->places[i].reg, 20, 0);
    }
    if (callee->kind == CALL_VTABLE) {
        if (callee->metatype) {
            load(k, 16, 20, callee->offset);
        } else {
            load(k, 16, 20, 0);
            if (callee->masked) mask_isa(k, 16);
            load(k, 16, 16, callee->offset);
        }
        put(k, frame ? 0xD63F0200u : 0xD61F0200u);      /* blr or br x16 */
    } else if (frame) {
        me_emit_bl(k->m, k->t, callee->symbol);
    } else {
        me_emit_b(k->m, k->t, callee->symbol);
    }
    if (frame) {
        load(k, 20, 31, 16);
        put(k, 0xA8C27BFDu);    /* ldp x29, x30, [sp], #32 */
        put(k, 0xD65F03C0u);
    }
    *done = true;
    return true;
}

/* ---- Stored properties ---- */

/* The type that declares the field, seen from the conforming type. */
static const RtType *field_owner(Thunk *k, const RtField *f, size_t *index) {
    const RtType *t = k->c->type;
    for (; t && t->kind == RT_TY_NOMINAL; ) {
        const RtDecl *d = t->decl;
        if (d->nfields && f >= d->fields && f < d->fields + d->nfields) { *index = (size_t)(f - d->fields); return t; }
        t = conf_substitute(k->e, d->superclass, &d->sig, t->args, t->nargs);
    }
    rt_refuse(k->e, "thunk: a stored property that the type does not have");
    return NULL;
}

/* The address of the field. `self` is where the outer self is. */
static bool field_place(Thunk *k, const RtType *owner, size_t index, Loc *out) {
    Loc self = k->params[k->outer->abi.nparams - 1u];
    const RtDecl *d = owner->decl;
    if (d->kind != RT_DECL_CLASS) {
        const RtLayout *l = layout(k, owner);
        if (!l) return false;
        if (l->fixed) { *out = at_offset(self, l->offsets[index]); return true; }
        /* The metadata of a generic struct has the offsets after its arguments. */
        if (d->kind != RT_DECL_STRUCT || d->resilient)
            return rt_refuse(k->e, "thunk: the place of a stored property is not known");
        if (!metadata(k, owner)) return false;
        access(k, false, false, 9, 0, 16u + 8u * (uint32_t)rt_key_arguments(&d->sig) + 4u * (uint32_t)index, 4);
    } else {
        uint32_t off;
        int base = loc_base(k, self, 14, &off);
        load(k, 14, base, off);
        const RtLayout *l = rt_decl_layout(k->e, d);
        if (!l) return rt_refuse(k->e, "thunk: no layout for a class");
        uint32_t ref = slot(k, 8, 8);
        *out = (Loc){ true, ref, 0 };
        if (l->fixed) {
            store(k, 14, SLOTS, ref);
            out->offset = l->offsets[index];
            return true;
        }
        if (param_count(&d->sig)) return rt_refuse(k->e, "thunk: the place of a stored property is not known");
        const char *sym = rt_field_offset_symbol(k->e, d, &d->fields[index]);
        if (!sym) return false;
        cg_emit_got_load_x(k->m, k->t, 9, sym);
        load(k, 9, 9, 0);
        put(k, 0x8B0901CEu);        /* add x14, x14, x9 */
        store(k, 14, SLOTS, ref);
        return true;
    }
    load(k, 10, SLOTS, self.slot);
    put(k, 0x8B090149u);            /* add x9, x10, x9 */
    *out = (Loc){ true, slot(k, 8, 8), 0 };
    store(k, 9, SLOTS, out->slot);
    return true;
}

/* Reports the access to a class's property. `buffer` has 24 bytes. */
static void begin_access(Thunk *k, Loc field, Loc buffer, uint16_t flags) {
    loc_address(k, 0, field);
    loc_address(k, 1, buffer);
    put(k, me_movz_x(2, flags));
    put(k, me_movz_x(3, 0));
    me_emit_bl(k->m, k->t, "_swift_beginAccess");
}

/* A new owned reference from a weak or unowned field. */
static bool load_reference(Thunk *k, const RtField *f, bool native, Loc *field) {
    Loc out = frame_loc(slot(k, 8, 8));
    if (f->ref == RT_REF_WEAK || !native) {
        loc_address(k, 0, *field);
        me_emit_bl(k->m, k->t, f->ref == RT_REF_WEAK ? (native ? "_swift_weakLoadStrong"
                                                               : "_swift_unknownObjectWeakLoadStrong")
                                                     : "_swift_unknownObjectUnownedLoadStrong");
    } else {
        loc_address(k, 14, *field);
        load(k, 0, 14, 0);
        store(k, 0, SLOTS, out.slot);
        me_emit_bl(k->m, k->t, "_swift_unownedRetainStrong");
        *field = out;
        return true;
    }
    store(k, 0, SLOTS, out.slot);
    *field = out;
    return true;
}

static bool store_reference(Thunk *k, const RtField *f, bool native, Loc field, const Value *v) {
    if (f->ref == RT_REF_WEAK || !native) {
        uint32_t off;
        int base = loc_base(k, v->at, 1, &off);
        load(k, 1, base, off);
        loc_address(k, 0, field);
        me_emit_bl(k->m, k->t, f->ref == RT_REF_WEAK ? (native ? "_swift_weakAssign" : "_swift_unknownObjectWeakAssign")
                                                     : "_swift_unknownObjectUnownedAssign");
    } else {
        uint32_t off;
        int base = loc_base(k, v->at, 14, &off);
        load(k, 0, base, off);
        me_emit_bl(k->m, k->t, "_swift_unownedRetain");
        base = loc_base(k, v->at, 14, &off);
        load(k, 9, base, off);
        loc_address(k, 10, field);
        load(k, 0, 10, 0);
        store(k, 9, 10, 0);
        me_emit_bl(k->m, k->t, "_swift_unownedRelease");
    }
    return !v->owned || value_op(k, RT_OP_DESTROY, v->type, v->at, v->at);
}

/* Copies (or moves) a value to where the caller wants it. */
static bool deliver(Thunk *k, Value *from, const Value *to) {
    if (!to->parts) return convert(k, from->type, from->owned, to->at, to->form, from->at, from->form);
    if (!split(k, from)) return false;
    if (from->nparts != to->nparts) return rt_refuse(k->e, "thunk: tuple types that do not correspond");
    for (size_t i = 0; i < to->nparts; i++)
        if (!deliver(k, &from->parts[i], &to->parts[i])) return false;
    return true;
}

/* Replaces the value of a field by the caller's. */
static bool assign(Thunk *k, Value *from, Value *field) {
    if (from->parts) {
        if (!split(k, field) || field->nparts != from->nparts)
            return rt_refuse(k->e, "thunk: tuple types that do not correspond");
        for (size_t i = 0; i < from->nparts; i++)
            if (!assign(k, &from->parts[i], &field->parts[i])) return false;
        return true;
    }
    bool same;
    Loc at = from->at;
    if (!same_form(k, from->form, field->form, field->type, &same)) return false;
    if (!same || !from->owned) {
        if (!temporary(k, field->type, &at) ||
            !convert(k, field->type, from->owned, at, field->form, from->at, from->form)) return false;
    }
    const RtLayout *l = layout(k, field->type);
    if (!l) return false;
    if (l->fixed && l->pod) { copy_bytes(k, field->at, at, l->size); return true; }
    return value_op(k, RT_OP_TAKE_ASSIGN, field->type, field->at, at);
}

/* The rest of a coroutine: x0 is the buffer. */
static const char *emit_resume(Thunk *k, bool end_access) {
    size_t n = strlen(k->symbol) + 12u;
    char *name = ARENA_ALLOC_N(k->e->arena, char, n);
    snprintf(name, n, "%s.resume", k->symbol);
    cg_emit_align_text(k->e->mod);
    me_def_here(k->m, name, k->t, false, false, false);
    if (end_access) me_emit_b(k->m, k->t, "_swift_endAccess");
    else put(k, 0xD65F03C0u);
    return name;
}

static bool emit_stored(Thunk *k, const ConfWitness *w, RtMethodKind kind) {
    const ConfSignature *os = &k->outer->sig;
    const ConfAbi *oa = &k->outer->abi;
    const RtField *f = w->field;
    if (!f) return rt_refuse(k->e, "thunk: no stored property is given");
    if (os->self_kind == CONF_SELF_METATYPE || os->self_kind == CONF_SELF_NONE || !oa->self)
        return rt_refuse(k->e, "thunk: a stored property for a static requirement");
    if (kind == RT_M_METHOD || kind == RT_M_INIT) return rt_refuse(k->e, "thunk: a stored property for a function");
    size_t index;
    const RtType *owner = field_owner(k, f, &index);
    if (!owner) return false;
    bool is_class = owner->decl->kind == RT_DECL_CLASS, checked = is_class && f->is_var;
    Side side = { .sig = { .sig = &owner->decl->sig }, .args = owner->args, .nargs = owner->nargs };
    Value field = { .form = { &side, f->type, false } };
    field.type = actual(k, field.form);
    const RtType *object = is_optional(field.type) ? field.type->args[0] : field.type;
    bool native = conf_native_class(object), plain = f->ref == RT_REF_STRONG || f->ref == RT_REF_UNMANAGED;
    bool same;

    if (oa->coroutine) {
        if (!plain) return rt_refuse(k->e, "thunk: a coroutine for a weak or unowned property");
        if (kind == RT_M_MODIFY && !f->is_var) return rt_refuse(k->e, "thunk: a constant for a settable property");
        if (!same_form(k, (Form){ k->outer, os->yields, false }, field.form, field.type, &same)) return false;
        if (!same || (kind == RT_M_READ && os->yields->kind == RT_TY_TUPLE))
            return rt_refuse(k->e, "thunk: a stored property is yielded with another convention");
        const char *resume = emit_resume(k, checked);
        begin_function(k);
        open_frame(k);
        save_arguments(k);
        if (!make_environment(k) || !field_place(k, owner, index, &field.at)) return false;
        if (checked) begin_access(k, field.at, (Loc){ true, k->context, 0 }, kind == RT_M_MODIFY ? 0x21 : 0x20);
        for (size_t i = 0; i < oa->nresults; i++) load_slot(k, &oa->results[i], field.at, false);
        me_emit_adr_sym(k->m, k->t, 0, resume);
        leave_frame(k);
        finish_frame(k);
        return true;
    }

    /* A plain load of a trivial field of a struct needs no frame. */
    const RtLayout *fl = NULL, *ol = NULL;
    if (kind == RT_M_GETTER && !is_class && plain) {
        fl = layout(k, field.type);
        ol = layout(k, owner);
        if (!fl || !ol) return false;
        if (!same_form(k, (Form){ k->outer, os->result, false }, field.form, field.type, &same)) return false;
        if (same && fl->fixed && ol->fixed && fl->pod && !oa->buffered && !os->nparams && oa->self->passing == CONF_PASS_ADDRESS) {
            bool direct = true;
            for (size_t i = 0; i < oa->nresults; i++) direct = direct && !oa->results[i].formal_address;
            /* One tuple in the field and in the result: the same offsets, or a single leaf. */
            direct = direct && (oa->nresults == 1 || oa->direct_size == fl->size) && oa->nresults <= 1;
            if (direct) {
                begin_function(k);
                for (size_t i = 0; i < oa->nreturned; i++)
                    move_unit(k, false, &oa->returned[i].unit, oa->returned[i].reg, 20, ol->offsets[index]);
                put(k, 0xD65F03C0u);
                return true;
            }
        }
    }

    begin_function(k);
    open_frame(k);
    save_arguments(k);
    if (!make_environment(k) || !field_place(k, owner, index, &field.at)) return false;
    size_t at = 0;
    Value value;
    if (kind == RT_M_GETTER) {
        Form r = { k->outer, os->result, false };
        if (checked) begin_access(k, field.at, frame_loc(slot(k, 24, 8)), 0);
        if (!plain) {
            if (!load_reference(k, f, native, &field.at)) return false;
            field.owned = true;
        }
        if (!take(k, oa->results, oa->nresults, k->results, &at, r, false, actual(k, r), &value)) return false;
        if (needs_some(value.type, field.type)) return rt_refuse(k->e, "thunk: a property of another type");
        if (!deliver(k, &field, &value)) return false;
        for (size_t i = 0; i < oa->nreturned; i++) load_place(k, &oa->returned[i], k->home, false);
    } else {
        Form p = { k->outer, os->params[0].type, false };
        if (!f->is_var) return rt_refuse(k->e, "thunk: a constant for a settable property");
        if (checked) begin_access(k, field.at, frame_loc(slot(k, 24, 8)), 1);
        if (!take(k, oa->params, oa->nparams, k->params, &at, p, false, actual(k, p), &value)) return false;
        if (vague(value.type)) value.type = field.type;
        if (plain ? !assign(k, &value, &field) : !store_reference(k, f, native, field.at, &value)) return false;
    }
    leave_frame(k);
    finish_frame(k);
    return true;
}

/* ---- Enum cases ---- */

static uint32_t case_number(Thunk *k, const RtDecl *d, size_t index, const RtLayout *l) {
    const RtEnumLayout *el = l->fixed ? rt_enum_layout(k->e, d) : NULL;
    if (el && el->order) return el->order[index];
    uint32_t payloads = 0, before = 0;
    bool has = d->cases[index].payload != NULL;
    for (size_t i = 0; i < d->ncases; i++) {
        payloads += d->cases[i].payload != NULL;
        before += i < index && (d->cases[i].payload != NULL) == has;
    }
    return has ? before : payloads + before;
}

static bool emit_case(Thunk *k, const ConfWitness *w) {
    const ConfSignature *os = &k->outer->sig;
    const ConfAbi *oa = &k->outer->abi;
    const RtType *type = k->c->type;
    const RtDecl *d = type->decl;
    const RtCase *c = w->enum_case;
    if (!c || d->kind != RT_DECL_ENUM || c < d->cases || c >= d->cases + d->ncases)
        return rt_refuse(k->e, "thunk: a case that the type does not have");
    if (os->self_kind != CONF_SELF_METATYPE || oa->coroutine)
        return rt_refuse(k->e, "thunk: an enum case for an instance requirement");
    begin_function(k);
    open_frame(k);
    save_arguments(k);
    if (!make_environment(k)) return false;

    Form r = { k->outer, os->result, false };
    size_t at = 0;
    Value result;
    if (!os->result || !take(k, oa->results, oa->nresults, k->results, &at, r, false, actual(k, r), &result))
        return rt_refuse(k->e, "thunk: a requirement without a result for an enum case");
    bool some = needs_some(result.type, type);
    if (result.parts || (!some && !conf_same_type(result.type, type)) ||
        (some && !conf_same_type(result.type->args[0], type)))
        return rt_refuse(k->e, "thunk: another result than the enum");
    const RtLayout *l = layout(k, type);
    if (!l) return false;

    Side side = { .sig = { .sig = &d->sig }, .args = type->args, .nargs = type->nargs };
    /* One associated value may itself be a tuple. */
    bool tuple = c->payload && c->payload->kind == RT_TY_TUPLE && c->payload->nelems > 1 && os->nparams != 1;
    size_t fields = !c->payload ? 0 : tuple ? c->payload->nelems : 1;
    if (os->nparams != fields) return rt_refuse(k->e, "thunk: another number of associated values");
    if (c->payload) {
        Value payload = { .form = { &side, c->payload, false }, .at = result.at };
        payload.type = actual(k, payload.form);
        if (c->indirect) {
            if (thin_in_tuple(payload.type)) return rt_refuse(k->e, "thunk: a metatype in a tuple");
            if (!metadata(k, payload.type)) return false;
            me_emit_bl(k->m, k->t, "_swift_allocBox");
            payload.at = (Loc){ true, slot(k, 8, 8), 0 };
            store(k, 1, SLOTS, payload.at.slot);
            uint32_t off;
            int base = loc_base(k, result.at, 15, &off);
            store(k, 0, base, off);
        }
        if (tuple && !split(k, &payload)) return false;
        at = 0;
        for (size_t i = 0; i < fields; i++) {
            Value v, *to = tuple ? &payload.parts[i] : &payload;
            Form p = { k->outer, os->params[i].type, false };
            if (os->params[i].variadic || os->params[i].ownership == RT_OWN_INOUT)
                return rt_refuse(k->e, "thunk: an associated value of another kind");
            if (!take(k, oa->params, oa->nparams, k->params, &at, p, false, actual(k, p), &v)) return false;
            if (!assemble(k, &v, to->at, to->form, to->type, false)) return false;
        }
    }
    /* The runtime's function writes any tag. */
    if (!metadata(k, type)) return false;
    mov(k, 2, 0);
    loc_address(k, 0, result.at);
    me_emit_mov_imm64(k->m, k->t, 1, case_number(k, d, (size_t)(c - d->cases), l));
    value_witness(k, 2, 104);
    if (some && !mark_some(k, result.type, result.at)) return false;
    for (size_t i = 0; i < oa->nreturned; i++) load_place(k, &oa->returned[i], k->home, false);
    leave_frame(k);
    finish_frame(k);
    return true;
}

/* ---- Entry points ---- */

static bool emit_call(Thunk *k, const ConfWitness *w, RtMethodKind kind) {
    if (!w->member) return rt_refuse(k->e, "thunk: the member that meets a requirement is not described");
    Side inner = { .args = w->subst, .nargs = w->nsubst };
    RtMethodKind own = w->kind == CONF_W_CLASS_METHOD && w->method ? w->method->kind : kind;
    if (!conf_signature(k->e, w->member, own, &inner.sig)) return false;
    /* A requirement that returns self's own type may be met by an init, but the callee is not a witness itself. */
    inner.sig.rep = CONF_REP_PLAIN;
    conf_resolve(k->e, &inner.sig);
    if (!conf_abi(k->e, &inner.sig, &inner.abi)) return false;
    Callee callee = { .kind = CALL_SYMBOL, .symbol = w->symbol };
    if (w->kind == CONF_W_CLASS_METHOD) {
        if (!class_callee(k, w, inner.sig.self_kind == CONF_SELF_METATYPE, &callee)) return false;
    } else if (!w->symbol) {
        return rt_refuse(k->e, "thunk: no function for a requirement");
    }
    bool done;
    if (!try_short(k, &inner, &callee, &done)) return false;
    if (done) return true;
    begin_function(k);
    open_frame(k);
    save_arguments(k);
    if (!make_environment(k) || !forward(k, &inner, callee, NULL)) return false;
    finish_frame(k);
    return true;
}

const char *conf_emit_witness(RtEmit *e, const ConfConformance *c, size_t index) {
    if (index >= c->proto->nmembers) { rt_refuse(e, "thunk: no such requirement"); return NULL; }
    const ConfRequirement *r = &c->proto->members[index];
    const ConfWitness *w = &c->witnesses[index];
    const char *symbol = conf_witness_symbol(e, c, r);
    if (!symbol) return NULL;
    MeBuilder *m = &e->mod->me;
    int known = me_find_sym(m, symbol);
    if (known >= 0 && m->syms[known].sec_idx >= 0) return symbol;
    if (c->type->kind != RT_TY_NOMINAL) { rt_refuse(e, "thunk: %s is not met by a nominal type", symbol); return NULL; }

    Side outer = { 0 };
    if (!conf_signature(e, r->member, r->kind, &outer.sig)) return NULL;
    outer.sig.rep = CONF_REP_WITNESS;
    outer.sig.also = c->proto->reqs;
    outer.sig.nalso = c->proto->nreqs;
    conf_resolve(e, &outer.sig);
    if (!conf_abi(e, &outer.sig, &outer.abi)) return NULL;
    if (outer.abi.async || r->async) { rt_refuse(e, "thunk: async requirement %s", symbol); return NULL; }
    requirement_arguments(e, c, &outer);

    Pending *pending = NULL;
    unsigned counter = 0;
    Thunk k = { .e = e, .m = m, .t = e->mod->secs.text, .symbol = symbol, .c = c, .outer = &outer,
                .pending = &pending, .counter = &counter };
    bool ok = false;
    switch (w->kind) {
    case CONF_W_FUNCTION:
    case CONF_W_CLASS_METHOD: ok = emit_call(&k, w, r->kind); break;
    case CONF_W_STORED: ok = emit_stored(&k, w, r->kind); break;
    case CONF_W_ENUM_CASE: ok = emit_case(&k, w); break;
    case CONF_W_REQUIREMENT: rt_refuse(e, "thunk: self-conforming type for %s", symbol); break;
    case CONF_W_RUNTIME_DEFAULT: rt_refuse(e, "thunk: %s is left to the runtime", symbol); break;
    }
    if (!ok || !emit_pending(e, pending, &counter)) {
        rt_refuse(e, "thunk: %s", symbol);      /* keeps an earlier reason */
        return NULL;
    }
    return symbol;
}

bool conf_emit_dispatch_thunk(RtEmit *e, const ConfProtocol *p, size_t index) {
    size_t n;
    const ConfEntry *entries = conf_entries(e, p, &n);
    if (!entries) return false;
    if (index >= n || entries[index].kind != CONF_E_MEMBER)
        return rt_refuse(e, "thunk: no function in entry %zu of a protocol", index);
    const ConfRequirement *r = &p->members[entries[index].index];
    if (r->async) return rt_refuse(e, "thunk: async getter");
    const char *tq = entries[index].descriptor;
    size_t len = tq ? strlen(tq) : 0;
    if (len < 3 || strcmp(tq + len - 2, "Tq") != 0) return rt_refuse(e, "thunk: no name for a requirement");
    char *symbol = arena_copy_cstr(e->arena, tq);
    symbol[len - 1] = 'j';
    MeBuilder *m = &e->mod->me;
    int known = me_find_sym(m, symbol);
    if (known >= 0 && m->syms[known].sec_idx >= 0) return true;

    ConfSignature s;
    ConfAbi abi;
    if (!conf_signature(e, r->member, r->kind, &s)) return false;
    s.rep = CONF_REP_WITNESS;
    s.also = p->reqs;
    s.nalso = p->nreqs;
    if (!conf_abi(e, &s, &abi)) return false;
    if (abi.async) return rt_refuse(e, "thunk: async requirement %s", symbol);
    /* Every argument stays where it is. The table is the last one. */
    const ConfPlace *table_place = &abi.generics[abi.ngenerics - 1u].place;
    Thunk k = { .e = e, .m = m, .t = e->mod->secs.text, .symbol = symbol };
    cg_emit_align_text(e->mod);
    me_def_here(m, symbol, k.t, true, false, false);
    int reg = table_place->reg;
    if (table_place->where == CONF_ON_STACK) load(&k, reg = 16, 31, table_place->stack);
    load(&k, 16, reg, 8u * (uint32_t)(index + 1u));
    put(&k, 0xD61F0200u);       /* br x16 */
    return me_ok(m);
}
