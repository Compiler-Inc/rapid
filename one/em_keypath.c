/*
 * em_keypath.c: the code of a key path literal, and the functions that the runtime calls while it makes the instance.
 *
 * Measured with the stock compiler (6.4.4):
 * - The literal fills memory with the generic arguments, one word each, then with the captured arguments of all parts at
 *   their alignment, and calls swift_getKeyPath(pattern, memory).
 * - In the instance each part has a copy: its arguments from 0, rounded up to words, then the generic arguments. An
 *   accessor gets the address and size of that copy, so it finds the generic arguments from the end.
 *
 * Functions of ours get generic arguments in registers. In front of each stands an adapter that loads them from the
 * copy. It has the symbol, and its registers are those of the stock accessor.
 */
#include "em_closure.h"
#include "keypath.h"

#include <string.h>

enum { WORD = 8, ZERO = 31, SCRATCH = 9 };

static bool refuse(OneCx *cx, OneWhy why, SrcLoc loc, const char *text) {
    return one_refuse(cx, ONE_EMIT, why, ONE_CAP_KEYPATHS, loc, "%s", text);
}

/* ---- What lies in the memory of a literal ---- */

const AbiCall *keypath_words(OneCx *cx, const GenSig *sig, const Substs *subs, const GenSig *in) {
    const IrSig *lone = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = sig});
    if (!lone) return NULL;
    return subs ? abi_call_with(cx, lone, subs, in) : abi_call(cx, lone);
}

static const TlInfo *argument_info(OneCx *cx, const IrKeyPath *kp, const Ty *type, SrcLoc loc) {
    const TlInfo *info = tl_info(cx, tl_lower(cx, type, tl_opaque()), kp->generics);
    if (!info || !info->is.known) refuse(cx, ONE_WHY_UNKNOWN, loc, "the layout of an argument in a key path is not known");
    else if (!info->fixed) refuse(cx, ONE_WHY_TODO, loc, "an argument in a key path whose size is known only while the program runs");
    else if (!info->takable) refuse(cx, ONE_WHY_TODO, loc, "an argument in a key path that cannot be moved as bytes");
    else return info;
    return NULL;
}

/* Property descriptors have no hashable conformances; they carry only generic words, not subscript indices. */
static bool captures_args(const IrKeyPathPart *p) { return p->arg_count && p->hashable; }

bool keypath_args(OneCx *cx, const IrKeyPath *kp, uint32_t part, SrcLoc loc, KeyPathArgs *out) {
    const IrKeyPathPart *p = &kp->parts[part];
    *out = (KeyPathArgs){.offsets = ONE_NEW_N(cx->arena, uint32_t, p->arg_count + 1u), .align = 1, .trivial = true};
    if (!captures_args(p)) return true;
    for (uint32_t i = 0; i < p->arg_count; i++) {
        const TlInfo *info = argument_info(cx, kp, p->arg_types[i], loc);
        if (!info) return false;
        out->offsets[i] = keypath_round(out->size, info->align);
        out->size = out->offsets[i] + info->size;
        if (info->align > out->align) out->align = info->align;
        out->trivial &= info->is.trivial;
    }
    return true;
}

const uint32_t *keypath_buffer(OneCx *cx, const IrKeyPath *kp, SrcLoc loc, uint32_t *size) {
    const AbiCall *words = keypath_words(cx, kp->generics, NULL, NULL);
    uint32_t count = 0, at = words ? words->arg_count * WORD : 0, n = 0;
    if (!words) { refuse(cx, ONE_WHY_UNKNOWN, loc, "the generic arguments of a key path are not known"); return NULL; }
    for (uint32_t i = 0; i < kp->part_count; i++) count += kp->parts[i].arg_count;
    uint32_t *offsets = ONE_NEW_N(cx->arena, uint32_t, count + 1u);
    for (uint32_t i = 0; i < kp->part_count; i++) {
        if (!captures_args(&kp->parts[i])) { n += kp->parts[i].arg_count; continue; }
        for (uint32_t k = 0; k < kp->parts[i].arg_count; k++) {
            const TlInfo *info = argument_info(cx, kp, kp->parts[i].arg_types[k], loc);
            if (!info) return NULL;
            if (info->align > 16) { refuse(cx, ONE_WHY_TODO, loc, "an argument in a key path with a large alignment"); return NULL; }
            offsets[n] = at = keypath_round(at, info->align);
            at += info->size;
            n++;
        }
    }
    *size = at;
    return offsets;
}

/* ---- The literal ---- */

bool em_op_keypath(EmFn *e, const IrInst *i) {
    OneCx *cx = e->cx;
    if (i->at.number >= e->em->ir->keypaths.count) return refuse(cx, ONE_WHY_BUG, i->loc, "a key path that the module does not have");
    const IrKeyPath *kp = e->em->ir->keypaths.items[i->at.number];
    const char *pattern = rq_keypath_pattern(cx, kp, i->loc);
    const AbiCall *words = keypath_words(cx, kp->generics, i->at.subs, e->f->generics);
    uint32_t size = 0;
    const uint32_t *offsets = pattern && words ? keypath_buffer(cx, kp, i->loc, &size) : NULL;
    if (!offsets) return false;

    /* Finding metadata may call functions that take arguments on the stack: their room stays below the memory. */
    const uint32_t below = keypath_round(e->plan->outgoing_bytes, 16), room = size ? keypath_round(size, 16) + below : 0;
    const EmMem memory = {ZERO, below};
    if (room) em_adjust_sp(e, room, true);
    for (uint32_t k = 0; k < words->arg_count; k++) {
        if (!em_generic_argument(e, SCRATCH, &words->args[k])) return false;
        em_store(e, SCRATCH, em_at(memory, k * WORD), WORD);
    }
    for (uint32_t k = 0; k < i->operand_count; k++) {
        const TlInfo *info = tl_info(cx, i->operands[k]->ty, e->f->generics);
        if (!info || !info->fixed) return refuse(cx, ONE_WHY_BUG, i->loc, "an argument in a key path has no fixed size");
        if (info->size) em_copy_bytes(e, em_at(memory, offsets[k]), em_home(e, i->operands[k]), info->size);
    }
    if (room) em_lea(e, 1, memory);
    else em_const(e, 1, 0);
    em_symbol(e, 0, pattern, true);
    em_runtime(e, "swift_getKeyPath");
    if (room) em_adjust_sp(e, room, false);
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

/* ---- Code without a frame of ours ---- */

typedef struct Code {
    EmModule *em;
    int section;
    uint32_t start;
    const char *name;               /* as the object file has it */
} Code;

static const char *object_name(OneCx *cx, const char *symbol) { return one_printf(cx->arena, "_%s", symbol); }
static bool is_defined(EmModule *em, const char *name) {
    const int s = me_find_sym(em->me, name);
    return s >= 0 && em->me->syms[s].sec_idx >= 0;
}

static Code code_begin(EmModule *em, const char *symbol, bool shared) {
    Code c = {.em = em, .section = em->cg->secs.text, .name = object_name(em->cx, symbol)};
    me_align(em->me, c.section, 2);
    c.start = (uint32_t)em->me->secs[c.section].len;
    me_def_here(em->me, c.name, c.section, shared, shared, shared);
    return c;
}

static void put(Code *c, uint32_t word) { me_emit_u32(c->em->me, c->section, word); }

static bool code_end(Code *c, SrcLoc loc) {
    if (!me_ok(c->em->me)) return refuse(c->em->cx, ONE_WHY_BUG, loc, me_error(c->em->me));
    return em_range(c->em, (EmRange){.kind = EM_RANGE_CODE, .section = c->section, .start = c->start,
                                     .end = (uint32_t)c->em->me->secs[c->section].len, .symbol = c->name});
}

static void put_return(Code *c) { put(c, 0xD65F03C0u); }
static void put_number(Code *c, uint32_t reg, uint32_t n) {
    put(c, 0xD2800000u | (n & 0xFFFFu) << 5 | reg);
    if (n >> 16) put(c, 0xF2A00000u | (n >> 16) << 5 | reg);
}
static void put_add(Code *c, uint32_t to, uint32_t a, uint32_t b) { put(c, 0x8B000000u | b << 16 | a << 5 | to); }
static void put_sub(Code *c, uint32_t to, uint32_t a, uint32_t b) { put(c, 0xCB000000u | b << 16 | a << 5 | to); }

/* Moves `size` bytes from x10 to x11, through x9; both registers move along. */
static void put_bytes(Code *c, uint32_t size) {
    while (size) {
        const uint32_t n = size >= 8 ? 8 : size >= 4 ? 4 : size >= 2 ? 2 : 1, log = n == 8 ? 3 : n == 4 ? 2 : n == 2 ? 1 : 0;
        put(c, 0x38400400u | log << 30 | n << 12 | 10u << 5 | 9u);
        put(c, 0x38000400u | log << 30 | n << 12 | 11u << 5 | 9u);
        size -= n;
    }
}

/* ---- Adapters ---- */

typedef struct Words { const AbiSpot *spots; uint32_t count, stack; } Words;

/* Where a function with the signature `sig` expects its generic arguments, in the order in which memory has them. */
static bool expected_words(KeyPathWrite *w, const IrSig *sig, Words *out) {
    OneCx *cx = w->em->cx;
    const AbiCall *call = sig ? abi_call(cx, sig) : NULL;
    if (!call) return refuse(cx, ONE_WHY_UNKNOWN, w->loc, "the calling convention of a function for a key path is not known");
    AbiSpot *spots = ONE_NEW_N(cx->arena, AbiSpot, call->generic_count + 1u);
    for (uint32_t i = 0; i < call->generic_count; i++) {
        const AbiGeneric *g = &call->generics[i];
        const AbiArg *a = &call->args[g->arg];
        if (g->step_count || g->of_instance || a->count != 1 || (a->spots->where != ABI_X && a->spots->where != ABI_STACK))
            return refuse(cx, ONE_WHY_BUG, w->loc, "a generic argument of a function for a key path is not passed by itself");
        spots[i] = *a->spots;
    }
    if (call->generic_count != w->words) return refuse(cx, ONE_WHY_BUG, w->loc, "the generic arguments of a key path do not match");
    *out = (Words){.spots = spots, .count = call->generic_count, .stack = call->stack_size};
    return true;
}

/* `args`, `size`: the registers with the address and the size of the instance's copy. */
static bool write_adapter(KeyPathWrite *w, const char *symbol, bool shared, const char *body, const IrSig *sig,
                          uint32_t args, uint32_t size) {
    Words words;
    if (!expected_words(w, sig, &words)) return false;
    MeBuilder *me = w->em->me;
    Code c = code_begin(w->em, symbol, shared);
    put_add(&c, SCRATCH, args, size);
    put_number(&c, 10, words.count * WORD);
    put_sub(&c, SCRATCH, SCRATCH, 10);
    if (words.stack) {
        put(&c, 0xA9BF7BFDu);                                /* stp x29, x30, [sp, #-16]! */
        put(&c, 0x910003FDu);                                /* mov x29, sp */
        for (uint32_t left = words.stack; left;) {
            const uint32_t n = left > 4080 ? 4080 : left;
            put(&c, 0xD10003FFu | n << 10);                  /* sub sp, sp, #n */
            left -= n;
        }
    }
    for (uint32_t i = 0; i < words.count; i++) {
        const AbiSpot *s = &words.spots[i];
        const bool in_register = s->where == ABI_X;
        put(&c, 0xF8408400u | SCRATCH << 5 | (in_register ? s->reg : 10u));    /* ldr, [x9], #8 */
        if (in_register) continue;
        put(&c, 0x910003EBu);                                /* mov x11, sp */
        put_number(&c, 12, s->offset);
        put_add(&c, 11, 11, 12);
        put(&c, 0xF900016Au);                                /* str x10, [x11] */
    }
    if (!words.stack) {
        me_emit_b(me, c.section, object_name(w->em->cx, body));
    } else {
        me_emit_bl(me, c.section, object_name(w->em->cx, body));
        put(&c, 0x910003BFu);                                /* mov sp, x29 */
        put(&c, 0xA8C17BFDu);                                /* ldp x29, x30, [sp], #16 */
        put_return(&c);
    }
    return code_end(&c, w->loc);
}

bool keypath_write_adapters(KeyPathWrite *w, uint32_t part) {
    /* The registers of the stock accessors: (base), (value, base), (both arguments), (arguments), then size. */
    static const uint32_t first[] = {[RQ_KP_GET] = 1, [RQ_KP_SET] = 2, [RQ_KP_EQUALS] = 0, [RQ_KP_HASH] = 0};
    static const uint32_t sizes[] = {[RQ_KP_GET] = 2, [RQ_KP_SET] = 3, [RQ_KP_EQUALS] = 2, [RQ_KP_HASH] = 1};
    const IrKeyPathPart *p = &w->kp->parts[part];
    const IrFunc *const all[] = {[RQ_KP_GET] = p->getter, [RQ_KP_SET] = p->setter, [RQ_KP_EQUALS] = p->equals, [RQ_KP_HASH] = p->hash};
    if (!w->kp->generics) return true;
    for (uint32_t i = 0; i <= RQ_KP_HASH; i++) {
        if (!all[i]) continue;
        const char *symbol = sym_keypath_accessor(w->em->cx, w->kp, part, i);
        if (!symbol) return refuse(w->em->cx, ONE_WHY_UNKNOWN, w->loc, "the name of a function for a key path is not known");
        if (is_defined(w->em, object_name(w->em->cx, symbol))) continue;
        if (!write_adapter(w, symbol, true, all[i]->symbol, all[i]->sig, first[i], sizes[i])) return false;
    }
    return true;
}

/* ---- Making, copying and destroying an instance ---- */

static const char *helper_name(KeyPathWrite *w, uint32_t part, const char *what) {
    return one_printf(w->em->cx->arena, "%s.%u.%s", w->symbol, part, what);
}

/* (memory of the literal) -> (size, alignment minus one) */
bool keypath_write_layout(KeyPathWrite *w, uint32_t part, const KeyPathArgs *args, const char **symbol) {
    Code c = code_begin(w->em, *symbol = helper_name(w, part, "layout"), false);
    put_number(&c, 0, keypath_round(args->size, WORD) + w->words * WORD);
    put_number(&c, 1, (args->align > WORD ? args->align : WORD) - 1);
    put_return(&c);
    return code_end(&c, w->loc);
}

/* (memory of the literal, copy): the arguments move */
bool keypath_write_init(KeyPathWrite *w, uint32_t part, const KeyPathArgs *args, const char **symbol) {
    OneCx *cx = w->em->cx;
    const IrKeyPathPart *p = &w->kp->parts[part];
    uint32_t size, before = 0;
    const uint32_t *from = keypath_buffer(cx, w->kp, w->loc, &size);
    if (!from) return false;
    for (uint32_t i = 0; i < part; i++) before += w->kp->parts[i].arg_count;
    Code c = code_begin(w->em, *symbol = helper_name(w, part, "init"), false);
    for (uint32_t i = 0; i <= p->arg_count; i++) {
        const bool last = i == p->arg_count;
        if (!last && !p->hashable) continue;
        const TlInfo *info = last ? NULL : argument_info(cx, w->kp, p->arg_types[i], w->loc);
        const uint32_t bytes = info ? info->size : last ? w->words * WORD : 0;
        if (!bytes) continue;
        put_number(&c, 10, last ? 0 : from[before + i]);
        put_add(&c, 10, 0, 10);
        put_number(&c, 11, last ? keypath_round(args->size, WORD) : args->offsets[i]);
        put_add(&c, 11, 1, 11);
        put_bytes(&c, bytes);
    }
    put_return(&c);
    return code_end(&c, w->loc);
}

static const IrSig *raw_sig(KeyPathWrite *w, uint32_t pointers) {
    OneCx *cx = w->em->cx;
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, pointers + 1u);
    for (uint32_t i = 0; i <= pointers; i++)
        params[i] = (IrSlotTy){.ty = ty_builtin(cx, i < pointers ? "RawPointer" : "Word"), .conv = IR_IN_TRIVIAL};
    return ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = w->kp->generics, .params = params, .param_count = pointers + 1u});
}

static bool begin_helper(KeyPathWrite *w, const char *symbol, uint32_t pointers, IrB *b) {
    const IrSig *sig = raw_sig(w, pointers);
    const char *body = keypath_body_symbol(w->em->cx, w->kp, symbol);
    if (!em_add_func(w->em, body, sig, NULL, w->loc, b)) return false;
    b->f->generics = w->kp->generics;
    return !w->kp->generics || write_adapter(w, symbol, false, body, sig, 0, pointers);
}

static IrValue *argument_at(KeyPathWrite *w, IrB *b, uint32_t pointer, uint32_t offset, const Ty *type) {
    return em_ir_addr(b, em_ir_at(b, b->block->params.items[pointer], offset), tl_lower(w->em->cx, type, tl_opaque()));
}

/* destroy(copy, size), copy(from, to, size) */
bool keypath_write_witnesses(KeyPathWrite *w, uint32_t part, const KeyPathArgs *args, const char **destroy, const char **copy) {
    const IrKeyPathPart *p = &w->kp->parts[part];
    const uint32_t mark = one_mark(w->em->cx);
    IrB d, c;
    *destroy = NULL;
    *copy = "swift_copyKeyPathTrivialIndices";
    if (args->trivial) return true;
    if (!begin_helper(w, *destroy = helper_name(w, part, "destroy"), 1, &d)) return false;
    if (!begin_helper(w, *copy = helper_name(w, part, "copy"), 2, &c)) return false;
    for (uint32_t i = 0; i < p->arg_count; i++) {
        const Ty *type = p->arg_types[i];
        irb_destroy_addr(&d, argument_at(w, &d, 0, args->offsets[i], type));
        irb_copy_addr(&c, argument_at(w, &c, 0, args->offsets[i], type), argument_at(w, &c, 1, args->offsets[i], type), IR_F_INIT);
    }
    const uint32_t end = keypath_round(args->size, WORD);
    const Ty *word = ty_builtin(w->em->cx, "Word");
    for (uint32_t i = 0; i < w->words; i++) {
        IrValue *from = em_ir_addr(&c, em_ir_at(&c, c.block->params.items[0], end + i * WORD), word);
        IrValue *to = em_ir_addr(&c, em_ir_at(&c, c.block->params.items[1], end + i * WORD), word);
        irb_store(&c, irb_load(&c, from, IR_F_COPY), to, IR_F_INIT);
    }
    irb_return(&d, NULL);
    irb_return(&c, NULL);
    return one_clean_since(w->em->cx, mark);
}

/* ---- Functions that a record names ---- */

bool keypath_write_selector(KeyPathWrite *w, const char *symbol, const char *reference) {
    Code c = code_begin(w->em, symbol, false);
    const char *name = object_name(w->em->cx, reference);
    me_emit_adrp(w->em->me, c.section, 0, name);
    me_emit_ldr_pageoff64(w->em->me, c.section, 0, 0, name);
    put_return(&c);
    return code_end(&c, w->loc);
}

/* The number of the word that holds the table of `conf`; -1: none does. */
static int64_t passed_table(const AbiCall *words, const Conf *conf) {
    for (uint32_t i = 0; i < words->generic_count; i++) {
        const AbiGeneric *g = &words->generics[i];
        if (g->proto && g->proto == conf->proto && g->type == conf->type && !g->step_count) return (int64_t)i;
    }
    return -1;
}

/* (memory of the literal) -> witness table */
bool keypath_write_table(KeyPathWrite *w, const char *symbol, const Conf *conf, int64_t opened_word) {
    OneCx *cx = w->em->cx;
    MeBuilder *me = w->em->me;
    const AbiCall *words = opened_word >= 0 ? NULL : keypath_words(cx, w->kp->generics, NULL, NULL);
    const int64_t number = opened_word >= 0 ? opened_word : words ? passed_table(words, conf) : -1;
    const char *table = NULL, *access = NULL;
    if (number < 0) {
        while (conf->kind == CONF_INHERITED) conf = conf->base;   /* a superclass answers for the classes below it */
        if (conf->kind != CONF_CONCRETE || conf->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_OPENED | TY_HAS_SELF))
            return refuse(cx, ONE_WHY_TODO, w->loc, "a key path whose generic argument conforms by way of another conformance");
        table = conf->subs ? NULL : sym_witness_table(cx, conf->stated);
        if (!table) access = rq_witness_table_access(cx, conf, w->loc);
        if (!access && !table) return refuse(cx, ONE_WHY_UNKNOWN, w->loc, "the witness table for an argument of a key path is not known");
    }
    Code c = code_begin(w->em, symbol, false);
    if (access) {
        me_emit_b(me, c.section, object_name(cx, access));
        return code_end(&c, w->loc);
    }
    if (table) {
        const char *slot = rt_indirect_symbol(w->em->rt, object_name(cx, table));
        if (!slot) return refuse(cx, ONE_WHY_BUG, w->loc, "a pointer to a witness table cannot be made");
        me_emit_adrp(me, c.section, 0, slot);
        me_emit_ldr_pageoff64(me, c.section, 0, 0, slot);
    } else {
        put_number(&c, 10, (uint32_t)number * WORD);
        put(&c, 0xF86A6800u);                                /* ldr x0, [x0, x10] */
    }
    put_return(&c);
    return code_end(&c, w->loc);
}
