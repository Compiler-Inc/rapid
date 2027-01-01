/*
 * em_builtin_mem.c: memory, arrays of any type, questions about types, bridge objects, the version of the system.
 *
 * A type argument stands in the substitutions, not among the operands. An answer that
 * depends on a type is a constant if the layout is known here, else the runtime record is asked.
 */
#include "em_builtin.h"
#include "em_internal.h"
#include "em_regalloc.h"
#include "em_regcache.h"

/* ---- Plain memory ---- */

static void get(const Bi *b, int reg, uint32_t operand) { em_load(b->e, reg, bi_at(b, b->i->operands[operand], 0), 8); }

/* Whether the operands from `first` to the last are words or pointers. */
static bool words(const Bi *b, uint32_t first, uint32_t end) {
    for (uint32_t k = first; k < end; k++) {
        BiType t;
        if (!bi_operand(b, k, &t)) return false;
        if (t.fp || t.literal || t.lanes != 1 || t.bits != 64) return bi_wrong(b);
    }
    return true;
}

static bool parse_const_u64(const IrValue *v, uint64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP || !v->def->at.text.len)
        return false;
    uint64_t val = 0;
    for (uint32_t p = 0; p < v->def->at.text.len; p++) {
        unsigned d = (unsigned)(v->def->at.text.ptr[p] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    *out = val;
    return true;
}

/* Overlap-safe small copy (1..64B): loads every chunk from [src] into
 * scratch registers before storing any chunk to [dst], using overlapping
 * unscaled tail chunks when needed so bytes<=56 always fit in x11..x17
 * (leaving x0..x8 untouched) and bytes<=64 fit in x11..x17,x0. */
static void emit_small_copy(const Bi *b, int dst, int src, uint32_t bytes, bool allow_x0) {
    static const uint8_t regs[8] = {11, 12, 13, 14, 15, 16, 17, 0};
    struct { uint32_t off, sz; uint8_t r0, r1; } chunks[6];
    uint32_t nchunks = 0, rpos = 0, off = 0, left = bytes;
    const uint32_t rlim = allow_x0 ? 8u : 7u;
    while (left >= 16u && rpos + 2u <= rlim) {
        chunks[nchunks].off = off;
        chunks[nchunks].sz = 16u;
        chunks[nchunks].r0 = regs[rpos++];
        chunks[nchunks].r1 = regs[rpos++];
        nchunks++;
        off += 16u;
        left -= 16u;
    }
    if (left > 0) {
        if (left == 8u || (left < 8u && off >= 8u)) {
            chunks[nchunks].off = bytes - 8u;
            chunks[nchunks].sz = 8u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
        } else if (left > 8u) {
            chunks[nchunks].off = off;
            chunks[nchunks].sz = 8u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
            chunks[nchunks].off = bytes - 8u;
            chunks[nchunks].sz = 8u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
        } else if (left == 4u) {
            chunks[nchunks].off = off;
            chunks[nchunks].sz = 4u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
        } else if (left > 4u) {
            chunks[nchunks].off = off;
            chunks[nchunks].sz = 4u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
            chunks[nchunks].off = bytes - 4u;
            chunks[nchunks].sz = 4u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
        } else if (left == 2u) {
            chunks[nchunks].off = off;
            chunks[nchunks].sz = 2u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
        } else if (left == 3u) {
            chunks[nchunks].off = off;
            chunks[nchunks].sz = 2u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
            chunks[nchunks].off = bytes - 2u;
            chunks[nchunks].sz = 2u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
        } else {
            chunks[nchunks].off = off;
            chunks[nchunks].sz = 1u;
            chunks[nchunks].r0 = regs[rpos++];
            chunks[nchunks].r1 = 0;
            nchunks++;
        }
    }
    for (uint32_t k = 0; k < nchunks; k++) {
        uint32_t o = chunks[k].off, sz = chunks[k].sz, r0 = chunks[k].r0, r1 = chunks[k].r1;
        if (sz == 16u) a_put(b, 0xA9400000u | ((o / 8u) << 15) | (r1 << 10) | ((uint32_t)src << 5) | r0);
        else if (sz == 8u) a_put(b, 0xF8400000u | ((o & 0x1FFu) << 12) | ((uint32_t)src << 5) | r0);
        else if (sz == 4u) a_put(b, 0xB8400000u | ((o & 0x1FFu) << 12) | ((uint32_t)src << 5) | r0);
        else if (sz == 2u) a_put(b, 0x78400000u | ((o & 0x1FFu) << 12) | ((uint32_t)src << 5) | r0);
        else a_put(b, 0x38400000u | ((o & 0x1FFu) << 12) | ((uint32_t)src << 5) | r0);
    }
    for (uint32_t k = 0; k < nchunks; k++) {
        uint32_t o = chunks[k].off, sz = chunks[k].sz, r0 = chunks[k].r0, r1 = chunks[k].r1;
        if (sz == 16u) a_put(b, 0xA9000000u | ((o / 8u) << 15) | (r1 << 10) | ((uint32_t)dst << 5) | r0);
        else if (sz == 8u) a_put(b, 0xF8000000u | ((o & 0x1FFu) << 12) | ((uint32_t)dst << 5) | r0);
        else if (sz == 4u) a_put(b, 0xB8000000u | ((o & 0x1FFu) << 12) | ((uint32_t)dst << 5) | r0);
        else if (sz == 2u) a_put(b, 0x78000000u | ((o & 0x1FFu) << 12) | ((uint32_t)dst << 5) | r0);
        else a_put(b, 0x38000000u | ((o & 0x1FFu) << 12) | ((uint32_t)dst << 5) | r0);
    }
}

static bool copy_memory(EmFn *e, const IrInst *i, const char *function) {
    Bi b = bi_open(e, i);
    if (!words(&b, 0, 3)) return false;
    uint64_t bytes = 0;
    if (e->cx->options && e->cx->options->optimize != ONE_LEVEL_NONE &&
        parse_const_u64(i->operands[2], &bytes) && bytes <= 64u) {
        if (bytes) {
            em_get(e, 9, i->operands[0]);
            em_get(e, 10, i->operands[1]);
            emit_small_copy(&b, 9, 10, (uint32_t)bytes, true);
            em_regcache_clear(e);
        }
        return bi_done(&b);
    }
    for (int k = 0; k < 3; k++) get(&b, k, (uint32_t)k);
    em_runtime(e, function);
    return bi_done(&b);
}
bool em_builtin_MEMCPY(EmFn *e, const IrInst *i) { return copy_memory(e, i, "memcpy"); }
bool em_builtin_MEMMOVE(EmFn *e, const IrInst *i) { return copy_memory(e, i, "memmove"); }

/* (pointer, rw, locality, cacheType). rw: 0 read, 1 write; locality: 0 streaming, 1..3 L3..L1; cache: 0 icache, 1 dcache. */
bool em_builtin_PREFETCH(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType ptr;
    if (!bi_operand(&b, 0, &ptr) || !ptr.pointer) return bi_wrong(&b);
    uint32_t args[3] = {0, 3, 1};
    for (uint32_t k = 0; k < 3; k++) {
        BiType t;
        if (!bi_operand(&b, k + 1, &t)) return false;
        if (t.fp || t.literal || t.lanes != 1 || t.bits != 32) return bi_wrong(&b);
        const IrValue *v = i->operands[k + 1];
        if (!v->def || v->def->op != IR_INTEGER_LITERAL_OP || !v->def->at.text.len) continue;
        uint32_t val = 0;
        bool ok = true;
        for (uint32_t p = 0; p < v->def->at.text.len; p++) {
            unsigned d = (unsigned)(v->def->at.text.ptr[p] - '0');
            if (d > 9u || val * 10u + d > 3u) { ok = false; break; }
            val = val * 10u + d;
        }
        if (ok) args[k] = val;
    }
    uint32_t prfop = args[2] == 0 ? 0x08u : (args[0] ? 0x10u : 0x00u);
    if (args[1] == 0) prfop |= 1u;
    else if (args[1] == 2) prfop |= 2u;
    else if (args[1] == 1) prfop |= 4u;
    int rn = bi_get_reg(&b, 9, i->operands[0], ptr, false);
    a_put(&b, 0xF9800000u | ((uint32_t)rn << 5) | prfop);         /* prfm <prfop>, [xn] */
    return bi_done(&b);
}

/* The runtime wants the alignment minus one. An alignment of 0 becomes "whatever malloc gives" that way. */
bool em_builtin_ALLOC_RAW(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType r;
    if (!words(&b, 0, 2) || !bi_result(&b, 0, &r)) return false;
    if (!r.pointer) return bi_wrong(&b);
    get(&b, 0, 0);
    get(&b, 1, 1);
    a_sub_imm(&b, 1, 1, 1);
    em_runtime(e, "swift_slowAlloc");
    em_store(e, 0, bi_at(&b, i->results[0], 0), 8);
    return bi_done(&b);
}

bool em_builtin_DEALLOC_RAW(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (!words(&b, 0, 3)) return false;
    get(&b, 0, 0);
    get(&b, 1, 1);
    get(&b, 2, 2);
    a_sub_imm(&b, 2, 2, 1);
    em_runtime(e, "swift_slowDealloc");
    return bi_done(&b);
}

/* (count, stride, alignment) */
static bool stack_alloc(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType r;
    if (!words(&b, 0, 3) || !bi_result(&b, 0, &r)) return false;
    if (!r.pointer) return bi_wrong(&b);
    get(&b, 9, 0);
    get(&b, 10, 1);
    a_rrr(&b, A_MUL, 0, 9, 10);
    get(&b, 1, 2);
    a_sub_imm(&b, 1, 1, 1);
    if (!em_dynamic_alloc(e, i->results[0])) return false;
    em_store(e, 0, bi_at(&b, i->results[0], 0), 8);
    return bi_done(&b);
}
bool em_builtin_STACK_ALLOC(EmFn *e, const IrInst *i) { return stack_alloc(e, i); }
bool em_builtin_STACK_ALLOC_U(EmFn *e, const IrInst *i) { return stack_alloc(e, i); }

/* The allocation is known by its value, so that has to be found: through the instructions that only pass it on. */
bool em_builtin_STACK_DEALLOC(EmFn *e, const IrInst *i) {
    const IrValue *v = i->operands[0];
    while (v->def && (v->def->op == IR_MOVE_VALUE_OP || v->def->op == IR_COPY_VALUE_OP ||
                      v->def->op == IR_BEGIN_BORROW_OP || v->def->op == IR_MARK_DEPENDENCE_OP))
        v = v->def->operands[0];
    IrBuiltin id = v->def && v->def->op == IR_BUILTIN_OP ? ir_find_builtin(v->def->at.text) : IR_BI_NONE;
    if (id != IR_BI_STACK_ALLOC && id != IR_BI_STACK_ALLOC_U)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "stackDealloc of memory whose stackAlloc is not in sight");
    return em_dynamic_free(e, v);
}

/* ---- Types ---- */

static const Ty *type_argument(const Bi *b) {
    const Substs *s = b->i->at.subs;
    if (s && s->types && ty_known(s->types[0])) return s->types[0];
    bi_wrong(b);
    return NULL;
}

/* The layout of a formal type in generic storage; NULL: ask the runtime. */
static const TlInfo *fixed_layout(const EmFn *e, const Ty *t) {
    if (ty_is_dependent(t)) return NULL;
    const Ty *lowered = tl_lower(e->cx, t, tl_opaque());
    if (!ty_known(lowered)) return NULL;
    const TlInfo *info = tl_info(e->cx, lowered, e->f->generics);
    return info && info->is.known && info->fixed ? info : NULL;
}

typedef enum Question { ASK_SIZE, ASK_STRIDE, ASK_ALIGN, ASK_TRIVIAL, ASK_TAKABLE } Question;

static uint64_t answer(const TlInfo *info, Question q) {
    switch (q) {
    case ASK_SIZE: return info->size;
    case ASK_STRIDE: return info->stride;
    case ASK_ALIGN: return info->align;
    case ASK_TRIVIAL: return info->is.trivial;
    case ASK_TAKABLE: return info->takable;
    }
    return 0;
}

/* Value witness table: size at 64, stride at 72, flags at 80. Flags: alignment - 1 in the low byte, bit 16 not trivial,
 * bit 20 not movable by its bits. */
static bool ask_runtime(const Bi *b, const Ty *t, Question q) {
    if (!em_metadata(b->e, 9, t)) return false;
    em_load(b->e, 9, (EmMem){.base = 9, .offset = -8}, 8);
    if (q == ASK_SIZE || q == ASK_STRIDE) {
        em_load(b->e, 9, (EmMem){.base = 9, .offset = q == ASK_SIZE ? 64 : 72}, 8);
        return true;
    }
    em_load(b->e, 9, (EmMem){.base = 9, .offset = 80}, 4);
    if (q == ASK_ALIGN) {
        a_ubfx(b, 9, 9, 0, 8);
        a_add_imm(b, 9, 9, 1);
        return true;
    }
    a_ubfx(b, 9, 9, q == ASK_TRIVIAL ? 16 : 20, 1);
    a_cmp_imm(b, 9, 0);
    a_cset(b, 9, A_EQ);
    return true;
}

static bool ask(EmFn *e, const IrInst *i, Question q) {
    Bi b = bi_open(e, i);
    BiType r;
    const Ty *t = type_argument(&b);
    if (!t || !bi_result(&b, 0, &r)) return false;
    if (r.fp || r.lanes != 1 || r.bits != (q >= ASK_TRIVIAL ? 1 : 64)) return bi_wrong(&b);
    const TlInfo *info = fixed_layout(e, t);
    if (info) em_const(e, 9, answer(info, q));
    else if (!ask_runtime(&b, t, q)) return false;
    bi_set(&b, 9, r, 0, 0);
    return bi_done(&b);
}
bool em_builtin_SIZEOF(EmFn *e, const IrInst *i) { return ask(e, i, ASK_SIZE); }
bool em_builtin_STRIDEOF(EmFn *e, const IrInst *i) { return ask(e, i, ASK_STRIDE); }
bool em_builtin_ALIGNOF(EmFn *e, const IrInst *i) { return ask(e, i, ASK_ALIGN); }
bool em_builtin_IS_POD(EmFn *e, const IrInst *i) { return ask(e, i, ASK_TRIVIAL); }
bool em_builtin_IS_BT(EmFn *e, const IrInst *i) { return ask(e, i, ASK_TAKABLE); }

static bool put_answer(const Bi *b, uint32_t bits, uint64_t value) {
    BiType r;
    if (!bi_result(b, 0, &r)) return false;
    if (r.fp || r.lanes != 1 || r.bits != bits) return bi_wrong(b);
    em_const(b->e, 9, value);
    bi_set(b, 9, r, 0, 0);
    return bi_done(b);
}

/* Whether only the running program knows the type: a parameter, or an opaque type whose owner may change it. */
static bool depends(const Ty *t) { return ty_is_dependent(t) || (t->flags & TY_HAS_OPAQUE); }

bool em_builtin_IS_OPTIONAL(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    const Ty *t = type_argument(&b);
    if (!t) return false;
    if (ty_wrapped(e->cx, t)) return put_answer(&b, 1, 1);
    if (!depends(t)) return put_answer(&b, 1, 0);
    BiType r;
    if (!bi_result(&b, 0, &r)) return false;
    if (r.bits != 1) return bi_wrong(&b);
    if (!em_metadata(e, 0, t)) return false;
    em_runtime(e, "swift_isOptionalType");
    bi_set(&b, 0, r, 0, 0);
    return bi_done(&b);
}

/* Generic code is not specialized here, so a type that depends on parameters stays unknown, as without optimizer. */
bool em_builtin_IS_CONCRETE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    const Ty *t = type_argument(&b);
    if (!t) return false;
    if (t->flags & TY_HAS_OPAQUE)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_OPAQUE, i, "isConcrete of an opaque type is not measured");
    return put_answer(&b, 1, !depends(t));
}

/* An existential counts if Objective-C has it: AnyObject, a superclass or @objc protocols, and no other protocol but
 * markers. The superclass itself need not be one of Objective-C. */
static bool objc_existential(const Ty *t) {
    bool any = t->as.exist.any_object || t->as.exist.superclass;
    for (uint32_t k = 0; k < t->as.exist.proto_count; k++) {
        uint32_t flags = t->as.exist.protos[k]->flags;
        if (flags & DCL_F_MARKER) continue;
        if (!(flags & DCL_F_OBJC)) return false;
        any = true;
    }
    return any;
}

/* Measured: 0 cannot be a class, 1 is one, 2 only the runtime knows. Blocks count, metatypes and Optional do not.
 * -1: not measured. */
static int can_be_class(const Bi *b, const Ty *t) {
    switch (t->kind) {
    case TY_NOMINAL: return ty_is_class(b->e->cx, t, b->e->f->generics);
    case TY_SELF: return 1;
    case TY_FUNC: return t->as.func.rep == TY_REP_BLOCK;
    case TY_LFUNC: return t->as.lfunc->rep == IR_REP_BLOCK;
    case TY_TUPLE: case TY_METATYPE: case TY_EXIST_META: return 0;
    case TY_PARAM: case TY_ASSOC: return ty_is_class(b->e->cx, t, b->e->f->generics) ? 1 : 2;
    case TY_EXIST: return objc_existential(t);
    default: return -1;
    }
}

bool em_builtin_CAN_BE_CLASS(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    const Ty *t = type_argument(&b);
    if (!t) return false;
    int can = can_be_class(&b, t);
    if (can < 0) return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "canBeClass of a kind of type that is not measured");
    return put_answer(&b, 8, (uint64_t)can);
}

bool em_builtin_IS_SAME(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType r;
    if (!bi_result(&b, 0, &r)) return false;
    if (r.bits != 1) return bi_wrong(&b);
    for (uint32_t k = 0; k < 2; k++) {
        const Ty *t = i->operands[k]->ty;
        if (!t || (t->kind != TY_METATYPE && t->kind != TY_EXIST_META) || t->meta != TY_META_THICK) return bi_wrong(&b);
        get(&b, 9 + (int)k, k);                  /* the metadata; witness tables behind it do not matter */
    }
    a_cmp(&b, 9, 10);
    a_cset(&b, 9, A_EQ);
    bi_set(&b, 9, r, 0, 0);
    return bi_done(&b);
}

/* ---- Arrays: (target, source, count) or (target, count) ---- */

/* x2 = the bytes of x2 values. An empty type counts as one byte here, as the stock compiler copies it. */
static void scale_count(const Bi *b, const TlInfo *info) {
    em_const(b->e, 3, info->stride);
    a_rrr(b, A_MUL, 2, 2, 3);
}

/* For these sizes the entire source is read before any store, including
 * when the two addresses overlap. The register allocator uses the same
 * decision to keep values live across the transfer. */
uint32_t em_single_element_move(const EmFn *e, const IrInst *i) {
    if (!e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE ||
        i->operand_count != 3 || !i->at.subs || !i->at.subs->types ||
        !i->at.subs->sig || !i->at.subs->sig->param_count) return 0;
    switch (ir_find_builtin(i->at.text)) {
    case IR_BI_COPY_ARRAY: case IR_BI_TAKE_ARRAY:
    case IR_BI_ASSIGN_COPY: case IR_BI_ASSIGN_TAKE:
        break;
    default:
        return 0;
    }
    const IrInst *n = i->operands[2]->def;
    const Ty *t = i->at.subs->types[0];
    if (!n || n->op != IR_INTEGER_LITERAL_OP || !sv_eq_cstr(n->at.text, "1") || !ty_known(t)) return 0;
    const TlInfo *info = fixed_layout(e, t);
    if (!info || !info->is.trivial) return 0;
    uint32_t size = info->stride;
    return size > 0 && size <= 56u ? size : 0;
}

static bool array(EmFn *e, const IrInst *i, const char *function, const char *plain) {
    Bi b = bi_open(e, i);
    const Ty *t = type_argument(&b);
    if (!t || !words(&b, 0, i->operand_count)) return false;
    uint32_t bytes = em_single_element_move(e, i);
    if (bytes) {
        em_get(e, 9, i->operands[0]);
        em_get(e, 10, i->operands[1]);
        emit_small_copy(&b, 9, 10, bytes, false);
        em_regcache_clear(e);
        return bi_done(&b);
    }
    const TlInfo *info = fixed_layout(e, t);
    bool trivial = info && info->is.trivial;
    if (trivial && !plain) return bi_done(&b);
    int arguments = (int)i->operand_count;
    if (!trivial && !em_metadata(e, arguments, t)) return false;
    for (int k = 0; k < arguments; k++) get(&b, k, (uint32_t)k);
    if (trivial) scale_count(&b, info);
    em_runtime(e, trivial ? plain : function);
    return bi_done(&b);
}

/* The part of the name behind the stem says how source and target may overlap. */
typedef struct Overlap { const char *name, *function, *plain; } Overlap;
static bool array_overlap(EmFn *e, const IrInst *i, const char *stem, const Overlap *rows, size_t count) {
    Bi b = bi_open(e, i);
    StrView rest = bi_rest(&b, stem);
    for (size_t k = 0; k < count; k++)
        if (sv_eq_cstr(rest, rows[k].name)) return array(e, i, rows[k].function, rows[k].plain);
    return bi_wrong(&b);
}

bool em_builtin_DESTROY_ARRAY(EmFn *e, const IrInst *i) { return array(e, i, "swift_arrayDestroy", NULL); }
bool em_builtin_COPY_ARRAY(EmFn *e, const IrInst *i) { return array(e, i, "swift_arrayInitWithCopy", "memcpy"); }
bool em_builtin_ASSIGN_TAKE(EmFn *e, const IrInst *i) { return array(e, i, "swift_arrayAssignWithTake", "memcpy"); }
bool em_builtin_TAKE_ARRAY(EmFn *e, const IrInst *i) {
    static const Overlap rows[] = {
        {"NoAlias", "swift_arrayInitWithTakeNoAlias", "memcpy"},
        {"FrontToBack", "swift_arrayInitWithTakeFrontToBack", "memmove"},
        {"BackToFront", "swift_arrayInitWithTakeBackToFront", "memmove"},
    };
    return array_overlap(e, i, "takeArray", rows, sizeof rows / sizeof *rows);
}
bool em_builtin_ASSIGN_COPY(EmFn *e, const IrInst *i) {
    static const Overlap rows[] = {
        {"NoAlias", "swift_arrayAssignWithCopyNoAlias", "memcpy"},
        {"FrontToBack", "swift_arrayAssignWithCopyFrontToBack", "memmove"},
        {"BackToFront", "swift_arrayAssignWithCopyBackToFront", "memmove"},
    };
    return array_overlap(e, i, "assignCopyArray", rows, sizeof rows / sizeof *rows);
}

/* ---- Bridge objects: a reference with bits of its own at the top and the bottom ---- */

/* Bit 63: a tagged pointer of Objective-C, which is no address and is kept whole. Bit 62: an object of Objective-C. */
enum { TAGGED_BIT = 63, OBJC_BIT = 62 };
#define BRIDGE_ADDRESS 0x0FFFFFFFFFFFFFF8u

static bool result_word(const Bi *b, int reg) {
    if (b->i->result_count != 1 || b->i->results[0]->is_addr) return bi_wrong(b);
    em_store(b->e, reg, bi_at(b, b->i->results[0], 0), 8);
    return bi_done(b);
}

bool em_builtin_TO_BRIDGE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (!words(&b, 1, 2)) return false;
    get(&b, 9, 0);
    get(&b, 10, 1);
    a_rrr(&b, A_ORR, 9, 9, 10);
    return result_word(&b, 9);
}

bool em_builtin_FROM_BRIDGE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    get(&b, 9, 0);
    em_const(e, 10, BRIDGE_ADDRESS);
    a_rrr(&b, A_AND, 10, 9, 10);
    a_cmp_imm(&b, 9, 0);
    a_csel(&b, 9, 9, 10, A_MI);
    return result_word(&b, 9);
}

bool em_builtin_BRIDGE_BITS(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (i->operand_count != 1 || i->result_count != 1 || i->results[0]->is_addr) return bi_wrong(&b);
    const IrValue *src = i->operands[0], *dst = i->results[0];
    int sr = em_reg_of(e, src), dr = em_reg_of(e, dst);
    if (sr && dr) {
        em_regalloc_mov(e, dr, sr);
        return bi_done(&b);
    }
    if (sr) {
        em_store(e, sr, bi_at(&b, dst, 0), 8);
        return bi_done(&b);
    }
    if (dr) {
        em_load(e, dr, bi_at(&b, src, 0), 8);
        return bi_done(&b);
    }
    get(&b, 9, 0);
    return result_word(&b, 9);
}

/* (isObjCObject, isObjCTaggedPointer) */
bool em_builtin_BRIDGE_CLASS(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType object, tagged;
    if (!bi_result(&b, 0, &object) || !bi_result(&b, 1, &tagged)) return false;
    if (object.bits != 1 || tagged.bits != 1) return bi_wrong(&b);
    get(&b, 9, 0);
    a_ubfx(&b, 10, 9, OBJC_BIT, 1);
    bi_set(&b, 10, object, 0, 0);
    a_ubfx(&b, 10, 9, TAGGED_BIT, 1);
    bi_set(&b, 10, tagged, 0, 1);
    return bi_done(&b);
}

/* Bits that need not be an object. Whoever gets them owns them like one; the runtime ignores those that are none. */
bool em_builtin_BRIDGE_VALUE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (!words(&b, 0, 1)) return false;
    get(&b, 9, 0);
    if (!result_word(&b, 9)) return false;
    get(&b, 0, 0);
    em_runtime(e, "swift_bridgeObjectRetain");
    return bi_done(&b);
}

/* ---- The system ---- */

/* (major, minor, patch), each Int32. The function is in the library that the linker adds for the compiler. */
bool em_builtin_OS_AT_LEAST(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, r;
    if (!bi_operands_same(&b, 3, &t) || !bi_result(&b, 0, &r)) return false;
    if (t.bits != 32 || t.fp || t.lanes != 1 || !bi_same(t, r)) return bi_wrong(&b);
    uint32_t platform = e->cx->options->platform;
    if (platform != PLATFORM_IOS && platform != PLATFORM_IOSSIMULATOR)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_AVAILABILITY, i, "a version check that is measured for iOS only");
    em_const(e, 0, PLATFORM_IOS);                /* for the simulator too */
    for (int k = 0; k < 3; k++) em_load(e, k + 1, bi_at(&b, i->operands[k], 0), 4);
    em_runtime(e, "__isPlatformVersionAtLeast");
    em_store(e, 0, bi_at(&b, i->results[0], 0), 4);
    return bi_done(&b);
}
