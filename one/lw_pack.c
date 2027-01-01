/*
 * lw_pack.c: parameter packs.
 *
 * A pack is a list of addresses, one per element. Memory for elements is made next to it: on the stack for an element that
 * is known, and for all that an expansion stands for one tuple, whose size only the run time knows. `repeat pattern` is a
 * loop. In each round one element of every pack in the pattern is opened, and each `each x` in it is a placeholder for the
 * address of that element.
 */
#include "lw.h"
#include "tt_priv.h"
#include "ty_table.h"               /* ty_from_home, and which packs have the same shape */

/* Proposed for lw.h (REVIEW_BUILDERS.md, P44); these lines go when they are there. */
bool lw_has_expansion(const Ty *t);
uint32_t lw_pack_takes(const Ty *tuple, uint32_t from, const Ty *slot);
bool lw_pack_is(const Ty *whole, const Ty *slot);
IrValue *lw_tuple_elem(LwFn *f, IrValue *tuple, uint32_t index);
IrValue *lw_pack_elem(LwFn *f, IrValue *pack, uint32_t index);
IrValue *lw_pack_of_tuple(LwFn *f, IrValue *tuple, uint32_t first, const Ty *pack);
LwVal lw_own_pack(LwFn *f, IrValue *pack);
bool lw_put_pack(LwFn *f, LwVal pack, IrValue *whole, uint32_t first);
bool lw_pack_arg(LwFn *f, const TtArg *a, const IrSlotTy *slot, LwVal *out);
bool lw_expand_into(LwFn *f, const TtExpr *e, IrValue *tuple, uint32_t index, TlPattern pattern, LwCleanup *made);
bool lw_for_pack(LwFn *f, const TtStmt *s);
bool lw_is_open_element(const IrFunc *func, uint32_t id);
bool lw_captured_pack(LwFn *f, IrValue *pack, const Ty *tuple, LwVal *out);

/* Of the package for patterns (lw_flow.h). */
bool lw_make(LwFn *f, const TtExpr *e, LwVal *out);
bool lw_match(LwFn *f, const TtPat *pat, LwVal v, LwJump *otherwise);
bool lw_test(LwFn *f, const TtExpr *cond, LwJump *otherwise);

static bool bug(LwFn *f, const char *what) { return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_PACKS, f->b.loc, "%s", what); }
static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_PACKS, f->b.loc, "%s", what);
}
static bool todo(LwFn *f, const char *what) { return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_PACKS, f->b.loc, "%s", what); }

/* ---- Types ---- */

uint32_t ty_child_count(const Ty *t) {
    switch (t->kind) {
    case TY_NOMINAL: return t->as.nominal.arg_count;
    case TY_PACK: return t->as.pack.count;
    case TY_TUPLE: return t->as.tuple.count;
    case TY_FUNC: return t->as.func.param_count + 2;
    case TY_LFUNC: return t->as.lfunc->param_count + t->as.lfunc->result_count;
    case TY_EXIST: return t->as.exist.req_count + 1;
    case TY_OPAQUE: return t->as.opaque.subs ? t->as.opaque.subs->sig->param_count : 0;
    case TY_ASSOC: case TY_REF: case TY_OPENED: case TY_METATYPE: case TY_EXIST_META: case TY_SELF: case TY_ERROR_BOX:
    case TY_BLOCK_STORAGE: case TY_PACK_EXPANSION: return 1;
    default: return 0;
    }
}

const Ty *ty_child(const Ty *t, uint32_t i) {
    switch (t->kind) {
    case TY_NOMINAL: return t->as.nominal.args[i];
    case TY_PACK: return t->as.pack.elems[i];
    case TY_TUPLE: return t->as.tuple.elems[i].type;
    case TY_FUNC: {
        const TyFunc *f = &t->as.func;
        return i < f->param_count ? f->params[i].type : i == f->param_count ? f->result : f->thrown;
    }
    case TY_LFUNC: {
        const IrSig *s = t->as.lfunc;
        return i < s->param_count ? s->params[i].ty : s->results[i - s->param_count].ty;
    }
    case TY_EXIST: return i < t->as.exist.req_count ? t->as.exist.reqs[i].type : t->as.exist.superclass;
    case TY_OPAQUE: return t->as.opaque.subs->types[i];
    case TY_ASSOC: return t->as.assoc.base;
    case TY_REF: return t->as.ref.type;
    case TY_OPENED: return t->as.opened.exist;
    default: return t->as.inner;
    }
}

/* The first pack parameter in `t`. An expansion inside it goes over packs of its own. */
const Ty *ty_first_pack(const Ty *t) {
    if (!t || !(t->flags & TY_HAS_PACK) || t->kind == TY_PACK_EXPANSION) return NULL;
    if (t->kind == TY_PARAM) return t;
    const Ty *found = NULL;
    for (uint32_t i = 0, n = ty_child_count(t); i < n && !found; i++) found = ty_first_pack(ty_child(t, i));
    return found;
}

bool ty_even_packs(const GenSig *sig, const Ty *a, const Ty *b) {
    TyMachine *m = ty_machine(sig);
    const uint32_t x = m ? ty_machine_param(m, a) : UINT32_MAX, y = m ? ty_machine_param(m, b) : UINT32_MAX;
    return a == b || (m && x < sig->param_count && y < sig->param_count && ty_same_shape(m, x, y));
}

/* A pack in `t` that need not have as many elements as `pack`: nothing in the signature says so. */
static const Ty *other_shape(const GenSig *sig, const Ty *t, const Ty *pack) {
    if (!t || !(t->flags & TY_HAS_PACK) || t->kind == TY_PACK_EXPANSION) return NULL;
    if (t->kind == TY_PARAM) return ty_even_packs(sig, t, pack) ? NULL : t;
    const Ty *found = NULL;
    for (uint32_t i = 0, n = ty_child_count(t); i < n && !found; i++) found = other_shape(sig, ty_child(t, i), pack);
    return found;
}

const Ty *ty_uneven_pack(const GenSig *sig, const Ty *pattern) {
    const Ty *pack = ty_first_pack(pattern);
    return pack ? other_shape(sig, pattern, pack) : NULL;
}

uint32_t ty_expansion_depth(const Ty *t) {
    if (!t || !(t->flags & TY_HAS_PACK)) return 0;
    uint32_t deepest = 0;
    for (uint32_t i = 0, n = ty_child_count(t); i < n; i++) {
        const uint32_t depth = ty_expansion_depth(ty_child(t, i));
        if (depth > deepest) deepest = depth;
    }
    return deepest + (t->kind == TY_PACK_EXPANSION);
}

static bool mentions(const Ty *t, const Ty *element) {
    if (!t || !(t->flags & TY_HAS_PACK_ELEMENT)) return false;
    if (t == element) return true;
    for (uint32_t i = 0, n = ty_child_count(t); i < n; i++) if (mentions(ty_child(t, i), element)) return true;
    return false;
}

/* The first pack element in `t` that is not in `known`, which may be NULL. */
static const Ty *find_element(const Ty *t, const Ty *known) {
    if (!t || !(t->flags & TY_HAS_PACK_ELEMENT) || t->kind == TY_PACK_EXPANSION) return NULL;
    if (t->kind == TY_PACK_ELEMENT) return mentions(known, t) ? NULL : t;
    const Ty *found = NULL;
    for (uint32_t i = 0, n = ty_child_count(t); i < n && !found; i++) found = find_element(ty_child(t, i), known);
    return found;
}

static uint32_t count_of(const Ty *t) { return ty_is(t, TY_PACK) ? t->as.pack.count : ty_is(t, TY_TUPLE) ? t->as.tuple.count : 0; }
static const Ty *part(const Ty *t, uint32_t i) { return ty_is(t, TY_PACK) ? t->as.pack.elems[i] : t->as.tuple.elems[i].type; }

/* Whether the number of elements of this pack or tuple is known at run time only. */
bool lw_has_expansion(const Ty *t) {
    if (!(t->flags & TY_HAS_PACK)) return false;
    for (uint32_t i = 0, n = count_of(t); i < n; i++) if (ty_is(part(t, i), TY_PACK_EXPANSION)) return true;
    return false;
}

/* The number of elements of `tuple`, from `from` on, that a slot takes: UINT32_MAX if it is none for a pack of them. */
uint32_t lw_pack_takes(const Ty *tuple, uint32_t from, const Ty *slot) {
    if (!ty_is(slot, TY_PACK) || !ty_is(tuple, TY_TUPLE)) return UINT32_MAX;
    uint32_t n = slot->as.pack.count;
    if (from > tuple->as.tuple.count || tuple->as.tuple.count - from < n) return UINT32_MAX;
    for (uint32_t i = 0; i < n; i++) if (tuple->as.tuple.elems[from + i].type != slot->as.pack.elems[i]) return UINT32_MAX;
    return n;
}

/* Whether a slot holds a pack of one element, and `whole` is that element. */
bool lw_pack_is(const Ty *whole, const Ty *slot) {
    return ty_is(slot, TY_PACK) && slot->as.pack.count == 1 && slot->as.pack.elems[0] == whole;
}

/* ---- Loops ---- */

static IrValue *word(LwFn *f, int64_t n) { return irb_int(&f->b, ty_builtin(f->cx, "Word"), n); }

static IrValue *word_op(LwFn *f, const char *name, IrValue *a, IrValue *b, const char *result) {
    return irb_builtin(&f->b, name, NULL, ty_builtin(f->cx, result), (IrValue *[]){a, b}, 2);
}

/* The number of elements that `repeat pattern` gives. */
static IrValue *length_of(LwFn *f, const Ty *pattern) {
    const Ty *pack = ty_first_pack(pattern);
    if (!pack) { unknown(f, "an expansion without a parameter pack"); return word(f, 0); }
    const Ty *other = ty_uneven_pack(f->sig, pattern);
    if (other) {
        lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_PACKS, f->b.loc, "pack expansion requires that '%s' and '%s' have the same shape",
                  ty_str(f->cx, pack), ty_str(f->cx, other));
    }
    const Ty *each = ty_pack_expansion(f->cx, pack);
    const IrAttrs at = {.ty = ty_pack(f->cx, &each, 1)};
    return irb_inst(&f->b, IR_PACK_LENGTH_OP, NULL, 0, &at, NULL, 0)->results[0];
}

/* Walks over the elements of a pack or tuple, in either direction. */
typedef struct Walk {
    const Ty *whole;
    uint32_t at, known;          /* in front of `at`: so many elements that are no expansions, */
    ONE_VEC(const Ty *) spread;  /* and expansions with these patterns */
} Walk;

static Walk walk_over(const Ty *whole) { return (Walk){.whole = whole}; }

/* Where element `index` begins when all expansions in front of it are spread. NULL: at 0. */
static IrValue *walk_to(LwFn *f, Walk *w, uint32_t index) {
    for (; w->at < index; w->at++) {
        const Ty *t = part(w->whole, w->at);
        if (ty_is(t, TY_PACK_EXPANSION)) *ONE_PUSH(f->cx->arena, &w->spread) = t->as.inner;
        else w->known++;
    }
    for (; w->at > index; w->at--) {
        if (ty_is(part(w->whole, w->at - 1), TY_PACK_EXPANSION)) w->spread.count--;
        else w->known--;
    }
    IrValue *sum = NULL;
    for (uint32_t i = 0; i < w->spread.count; i++) {
        IrValue *n = length_of(f, w->spread.items[i]);
        sum = sum ? word_op(f, "add_Word", sum, n, "Word") : n;
    }
    if (!w->known) return sum;
    return sum ? word_op(f, "add_Word", sum, word(f, w->known), "Word") : word(f, w->known);
}

static IrValue *begins_at(LwFn *f, const Ty *whole, uint32_t index) {
    Walk w = walk_over(whole);
    return walk_to(f, &w, index);
}

/* The number `i` behind `begin`; either NULL: 0. */
static IrValue *shifted(LwFn *f, IrValue *begin, IrValue *i) {
    if (!begin) return i ? i : word(f, 0);
    return i ? word_op(f, "add_Word", begin, i, "Word") : begin;
}

/* A number for the elements that a round opens. Those of the tree come from the same counter. */
static uint32_t new_element_id(LwFn *f) {
    if (f->cx->hole_count < f->func->opened_count) f->cx->hole_count = f->func->opened_count;
    return tt_new_hole(f->cx);
}

typedef struct Loop {
    IrValue *index;              /* of this round, from 0 */
    uint32_t id;                 /* of the opened elements */
    bool reached, down;
    IrBlock *head, *done;
} Loop;

static void begin_round(LwFn *f, Loop *l, const Ty *pattern) {
    const Ty *pack = ty_first_pack(pattern);
    if (!pack) { unknown(f, "an expansion without a parameter pack"); return; }
    if (f->func->opened_count <= l->id) f->func->opened_count = l->id + 1;
    const IrAttrs at = {.ty = pack, .index = l->id};
    irb_inst(&f->b, IR_OPEN_PACK_ELEMENT_OP, &l->index, 1, &at, NULL, 0);
}

/* From 0 up to the length, or from `count` down to 0. */
static Loop begin_loop(LwFn *f, const Ty *pattern, uint32_t id, IrValue *count) {
    IrB *b = &f->b;
    Loop l = {.id = id, .reached = irb_reachable(b), .down = count != NULL};
    IrValue *start = count ? count : word(f, 0), *end = count ? word(f, 0) : length_of(f, pattern);
    l.head = irb_block(b);
    l.done = irb_block(b);
    IrBlock *round = irb_block(b);
    IrValue *at = irb_param(b, l.head, ty_builtin(f->cx, "Word"), false, IR_NONE);
    if (l.reached) {
        irb_br(b, l.head, &start, 1);
        irb_at(b, l.head);
        irb_cond_br(b, word_op(f, "cmp_eq_Word", at, end, "Int1"), l.done, round);
        irb_at(b, round);
    }
    l.index = l.down ? word_op(f, "sub_Word", at, word(f, 1), "Word") : at;
    begin_round(f, &l, pattern);
    return l;
}

static void end_loop(LwFn *f, const Loop *l) {
    IrB *b = &f->b;
    if (irb_reachable(b)) {
        IrValue *next = l->down ? l->index : word_op(f, "add_Word", l->index, word(f, 1), "Word");
        irb_br(b, l->head, &next, 1);
    }
    irb_at(b, l->reached ? l->done : NULL);
}

const Ty *ty_pack_round(OneCx *cx, const Ty *pattern, uint32_t id, const GenSig *sig) {
    const Ty *pack = ty_first_pack(pattern);
    return pack ? ty_from_home(cx, ty_pack_element(cx, id, pack), pattern, ty_machine(sig)) : pattern;
}

/* What `repeat pattern` is in one round. */
static const Ty *element_type(LwFn *f, const Ty *pattern, uint32_t id) {
    if (!(pattern->flags & TY_HAS_PACK)) return pattern;
    if (!f->sig) { bug(f, "a parameter pack outside of generic code"); return ty_unknown(f->cx); }
    const Ty *t = ty_pack_round(f->cx, pattern, id, f->sig);
    if (!ty_known(t)) unknown(f, "the type of one element of a parameter pack is not known");
    return t;
}

/* ---- Elements ---- */

static IrValue *index_op(LwFn *f, IrOp op, IrValue *index, IrValue *whole, const Ty *type) {
    const IrAttrs at = {.ty = type};
    return irb_inst(&f->b, op, (IrValue *[]){index, whole}, 2, &at, NULL, 0)->results[0];
}

/* The address of one element of a pack or of a tuple. */
static IrValue *element(LwFn *f, IrValue *whole, IrValue *index, const Ty *type) {
    return index_op(f, ty_is(whole->ty, TY_PACK) ? IR_PACK_ELEMENT_GET_OP : IR_TUPLE_PACK_ELEMENT_ADDR_OP, index, whole, type);
}

static void set_element(LwFn *f, IrValue *pack, IrValue *index, IrValue *addr) {
    irb_inst(&f->b, IR_PACK_ELEMENT_SET_OP, (IrValue *[]){addr, index, pack}, 3, NULL, NULL, 0);
}

/* An element that is no expansion. */
static IrValue *known_element(LwFn *f, IrValue *whole, Walk *w, uint32_t index) {
    return element(f, whole, shifted(f, walk_to(f, w, index), NULL), part(whole->ty, index));
}

IrValue *lw_tuple_elem(LwFn *f, IrValue *tuple, uint32_t index) {
    if (!lw_has_expansion(tuple->ty)) return irb_elem(&f->b, tuple, index);
    Walk w = walk_over(tuple->ty);
    return known_element(f, tuple, &w, index);
}

IrValue *lw_pack_elem(LwFn *f, IrValue *pack, uint32_t index) {
    Walk w = walk_over(pack->ty);
    return known_element(f, pack, &w, index);
}

/* ---- Cleanups ----
 * The elements that an expansion stands for, all of them or those of the rounds that are over. */

typedef struct Elements {
    IrValue *whole;              /* pack or tuple */
    uint32_t part;               /* the expansion in it */
    IrValue *count;              /* NULL: all */
} Elements;

static void destroy_elements(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    const Elements *e = data;
    const Ty *pattern = part(e->whole->ty, e->part)->as.inner;
    IrValue *begin = begins_at(f, e->whole->ty, e->part), *count = e->count ? e->count : length_of(f, pattern);
    Loop l = begin_loop(f, pattern, new_element_id(f), count);
    irb_destroy_addr(&f->b, element(f, e->whole, shifted(f, begin, l.index), element_type(f, pattern, l.id)));
    end_loop(f, &l);
}

static LwCleanup own_elements(LwFn *f, IrValue *whole, uint32_t index, IrValue *count) {
    const Ty *pattern = part(whole->ty, index)->as.inner;
    TlClass c = lw_class(f, pattern);
    if (!c.known) unknown(f, "it is not known how an element of a parameter pack is held");
    if (!c.known || c.trivial) return (LwCleanup){0};
    Elements *e = ONE_NEW(f->cx->arena, Elements);
    *e = (Elements){whole, index, count};
    return lw_push_cleanup(f, destroy_elements, e);
}

static void dealloc_pack(LwFn *f, void *pack, bool on_error) {
    (void)on_error;
    IrValue *v = pack;
    irb_inst(&f->b, IR_DEALLOC_PACK_OP, &v, 1, NULL, NULL, 0);
}

static IrValue *new_pack(LwFn *f, const Ty *type) {
    const IrAttrs at = {.ty = type};
    IrValue *pack = irb_inst(&f->b, IR_ALLOC_PACK_OP, NULL, 0, &at, NULL, 0)->results[0];
    lw_push_cleanup(f, dealloc_pack, pack);
    return pack;
}

static void destroy_pack(LwFn *f, void *data, bool on_error) {
    IrValue *pack = data;
    Walk w = walk_over(pack->ty);
    for (uint32_t i = count_of(pack->ty); i-- > 0;) {
        const Ty *t = part(pack->ty, i);
        const TlClass c = lw_class(f, ty_is(t, TY_PACK_EXPANSION) ? t->as.inner : t);
        if (c.known && c.trivial) continue;
        if (ty_is(t, TY_PACK_EXPANSION)) destroy_elements(f, &(Elements){pack, i, NULL}, on_error);
        else irb_destroy_addr(&f->b, known_element(f, pack, &w, i));
    }
}

/* All that the addresses in a pack point to is ours. */
LwVal lw_own_pack(LwFn *f, IrValue *pack) { return (LwVal){pack, lw_push_cleanup(f, destroy_pack, pack)}; }

/* ---- Packs and tuples ---- */

/* A pack, a tuple, or the only element of a tuple that is none for that reason. Its elements are visited in order. */
typedef struct Row {
    IrValue *v;
    Walk walk;
    bool alone, counted;         /* counted: the numbers of its elements need instructions */
} Row;

static Row row_of(IrValue *v, const Ty *pack) {
    return (Row){v, walk_over(v->ty), lw_pack_is(v->ty, pack), ty_is(v->ty, TY_PACK) || lw_has_expansion(v->ty)};
}

static IrValue *row_element(LwFn *f, Row *r, uint32_t index) {
    if (r->alone) return r->v;
    return r->counted ? known_element(f, r->v, &r->walk, index) : irb_elem(&f->b, r->v, index);
}

/* A pack of the addresses of elements that lie in a tuple, from number `first` on. It lasts until the scope ends. For a pack
 * without elements `tuple` may be NULL. */
IrValue *lw_pack_of_tuple(LwFn *f, IrValue *tuple, uint32_t first, const Ty *type) {
    IrValue *pack = new_pack(f, type);
    if (!count_of(type)) return pack;
    Row source = row_of(tuple, type);
    Walk target = walk_over(type);
    for (uint32_t i = 0; i < count_of(type); i++) {
        const Ty *t = part(type, i);
        if (!ty_is(t, TY_PACK_EXPANSION)) {
            IrValue *at = shifted(f, walk_to(f, &target, i), NULL);
            set_element(f, pack, at, row_element(f, &source, first + i));
            continue;
        }
        IrValue *from = walk_to(f, &source.walk, first + i), *to = walk_to(f, &target, i);
        Loop l = begin_loop(f, t->as.inner, new_element_id(f), NULL);
        IrValue *addr = element(f, tuple, shifted(f, from, l.index), element_type(f, t->as.inner, l.id));
        set_element(f, pack, shifted(f, to, l.index), addr);
        end_loop(f, &l);
    }
    return pack;
}

/* Initializes the elements of `whole`, a tuple or a pack, from `first` on with those of `pack`: taken if they are ours,
 * else copied. */
bool lw_put_pack(LwFn *f, LwVal pack, IrValue *whole, uint32_t first) {
    const uint32_t mark = one_mark(f->cx), how = IR_F_INIT | (pack.cleanup.index ? IR_F_TAKE : 0u);
    const Ty *type = pack.v->ty;
    const uint32_t room = lw_pack_is(whole->ty, type) ? 1 : count_of(whole->ty);
    if (!ty_is(type, TY_PACK) || room < first || room - first < count_of(type)) return bug(f, "a pack does not fit its target");
    Row source = row_of(pack.v, NULL), target = row_of(whole, type);
    lw_cleanup_off(f, pack.cleanup);
    for (uint32_t i = 0; i < count_of(type); i++) {
        const Ty *t = part(type, i);
        if (!target.alone && part(whole->ty, first + i) != t) return bug(f, "a pack does not fit its target");
        if (!ty_is(t, TY_PACK_EXPANSION)) {
            IrValue *from = row_element(f, &source, i);
            irb_copy_addr(&f->b, from, row_element(f, &target, first + i), how);
            continue;
        }
        IrValue *from = walk_to(f, &source.walk, i), *to = walk_to(f, &target.walk, first + i);
        Loop l = begin_loop(f, t->as.inner, new_element_id(f), NULL);
        const Ty *each = element_type(f, t->as.inner, l.id);
        IrValue *at = element(f, pack.v, shifted(f, from, l.index), each);
        irb_copy_addr(&f->b, at, element(f, whole, shifted(f, to, l.index), each), how);
        end_loop(f, &l);
    }
    return one_clean_since(f->cx, mark);
}

/* A parameter that is a pack, for a closure or local function: the addresses in it do not last, so that has a tuple of the
 * elements. */
bool lw_captured_pack(LwFn *f, IrValue *pack, const Ty *tuple, LwVal *out) {
    if (!ty_is(tuple, TY_TUPLE)) return bug(f, "a parameter pack is captured as something else");
    IrValue *memory = lw_temp(f, tuple);
    if (!lw_put_pack(f, lw_plain(pack), memory, 0)) return false;
    *out = (LwVal){memory, lw_push_destroy_addr(f, memory)};
    return true;
}

/* ---- Patterns ---- */

/* One `each x`: before the loop x is found, in the loop the node is a placeholder for an element of it. In a closure its
 * operand is, and lw_pack_closure.c makes a capture of that. */
typedef struct Each {
    TtExpr *node, before;
    IrValue *source;             /* a pack, or a tuple of one expansion */
    bool changes;                /* a pack that others may write to: each element is read in its round */
    bool in_closure;
} Each;

typedef struct Pattern {
    LwFn *f;
    ONE_VEC(Each) eaches;
    const Ty *own;               /* an element that this expansion opens, as soon as an `each x` tells */
    ONE_VEC(const Ty *) elements;    /* that types mention, one for each number */
    uint32_t closures;           /* around the node that is looked at, inside of the expansion */
} Pattern;

static void note_elements(Pattern *p, const Ty *t) {
    if (!t || p->own || !(t->flags & TY_HAS_PACK_ELEMENT) || t->kind == TY_PACK_EXPANSION) return;
    if (t->kind != TY_PACK_ELEMENT) {
        for (uint32_t i = 0, n = ty_child_count(t); i < n; i++) note_elements(p, ty_child(t, i));
        return;
    }
    for (uint32_t i = 0; i < p->elements.count; i++) {
        if (p->elements.items[i]->as.pack_element.id == t->as.pack_element.id) return;
    }
    *ONE_PUSH(p->f->cx->arena, &p->elements) = t;
}

static bool look_at(void *ctx, const TtExpr *e);

/* The values of a capture list are made outside of the closure. */
static void look_into(Pattern *p, const TtBody *closure) {
    const TtVisit visit = {.ctx = p, .expr = look_at};
    for (uint32_t i = 0; i < closure->capture_count; i++) tt_walk_expr(&visit, closure->captures[i].init);
    p->closures++;
    for (uint32_t i = 0; i < closure->stmt_count; i++) tt_walk_stmt(&visit, closure->stmts[i]);
    p->closures--;
}

static bool look_at(void *ctx, const TtExpr *e) {
    Pattern *p = ctx;
    if (e->kind == TT_E_PACK_EACH) {
        /* The tree is ours to change while this expansion is lowered; every node is reached through one that may be. */
        TtExpr *node = (TtExpr *)(uintptr_t)e;
        *ONE_PUSH(p->f->cx->arena, &p->eaches) = (Each){.node = node, .before = *e, .in_closure = p->closures != 0};
        /* An element that the type of x mentions already belongs to a loop around this one. */
        if (!p->own) p->own = find_element(e->ty, e->as.unary->ty);
        return false;
    }
    note_elements(p, e->ty);
    if (e->kind == TT_E_CLOSURE) {
        look_into(p, e->as.closure);
        return false;
    }
    if (tt_expr_shape(e->kind) == TT_SH_CAST) note_elements(p, e->as.cast.to);
    const Substs *subs = tt_expr_shape(e->kind) == TT_SH_CALL ? e->as.call.callee.subs
                       : tt_expr_shape(e->kind) == TT_SH_REF ? e->as.ref.subs
                       : tt_expr_shape(e->kind) == TT_SH_BUILTIN ? e->as.builtin.subs : NULL;
    for (uint32_t i = 0; subs && i < subs->sig->param_count; i++) note_elements(p, subs->types[i]);
    return e->kind != TT_E_PACK_EXPAND;
}

bool lw_is_open_element(const IrFunc *func, uint32_t id) {
    for (uint32_t b = 0; b < func->blocks.count; b++) {
        for (const IrInst *i = func->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_OPEN_PACK_ELEMENT_OP && i->at.index == id) return true;
        }
    }
    return false;
}

/* An element that the expansion opens; NULL: that cannot be told. Without an `each x`, types may mention elements of a loop
 * around it as well. Those are open already, since each expansion has a number of its own. */
static const Ty *own_element(const Pattern *p) {
    if (p->own || p->elements.count == 1) return p->own ? p->own : p->elements.items[0];
    const Ty *own = NULL;
    for (uint32_t i = 0; i < p->elements.count; i++) {
        const Ty *t = p->elements.items[i];
        if (lw_is_open_element(p->f->func, t->as.pack_element.id)) continue;
        if (own) return NULL;
        own = t;
    }
    return own;
}

/* A tuple as it is before the first round, whatever the rounds do to the variable it comes from. */
static IrValue *copy_of(LwFn *f, const TtExpr *e) {
    LwVal ignored;
    IrValue *memory = lw_temp(f, lw_type(f, e->ty));
    if (!lw_expr(f, e, lw_into(memory), &ignored)) return NULL;
    lw_push_destroy_addr(f, memory);
    return memory;
}

/* The pack, or a tuple that is one expansion, that stands behind `each`. */
static bool find_source(LwFn *f, Each *each) {
    const TtExpr *e = each->before.as.unary;
    /* What a closure reads when it is called is not what is there when it is made, unless that never changes. */
    if (each->in_closure && (e->kind != TT_E_VAR || !lw_var(f, e->as.ref.decl))) {
        return todo(f, "`each` of something that is no constant of the function, in a closure");
    }
    if (e->kind == TT_E_LOAD && ty_is(e->ty, TY_PACK_EXPANSION)) {
        e = e->as.load.place;
        each->changes = true;
    }
    const LwVar *var = e->kind == TT_E_VAR ? lw_var(f, e->as.ref.decl) : NULL;
    LwVal v = lw_plain(NULL);
    if (var && var->addr) v.v = var->addr;
    else if (e->kind == TT_E_LOAD) v.v = copy_of(f, e);
    else if (!lw_expr(f, e, lw_want(LW_BORROWED), &v)) return false;
    each->source = v.v;
    if (!v.v) return false;
    if (v.v->is_addr && count_of(v.v->ty) == 1 && ty_is(part(v.v->ty, 0), TY_PACK_EXPANSION)) return true;
    return todo(f, "`each` of something that is not one parameter pack");
}

/* The placeholder of an element is one for all `each x` in closures: they capture it once. */
static TtExpr *known_placeholder(const Pattern *p, const Each *each) {
    for (const Each *x = p->eaches.items; each->in_closure && x < each; x++) {
        if (x->in_closure && x->before.as.unary->as.ref.decl == each->before.as.unary->as.ref.decl &&
            x->before.ty == each->before.ty) return x->node->as.unary;
    }
    return NULL;
}

static bool open_each(LwFn *f, const Pattern *p, Each *each, const Loop *l) {
    TtExpr *node = each->node, *known = known_placeholder(p, each);
    if (known) {
        node->as.unary = known;
        return true;
    }
    const Ty *type = element_type(f, part(each->source->ty, 0)->as.inner, l->id);
    if (!ty_known(type)) return false;
    if (type != lw_type(f, node->ty)) return unknown(f, "an element of a parameter pack is held in another way");
    const uint32_t hole = tt_new_hole(f->cx);
    const LwVal x = lw_plain(element(f, each->source, l->index, type));
    lw_bind_hole(f, hole, each->changes ? lw_copy(f, x) : x);
    if (each->in_closure) node = node->as.unary = tt_expr(f->cx, TT_E_PLACEHOLDER, node->ty, node->loc);
    node->kind = TT_E_PLACEHOLDER;
    node->as.hole = hole;
    return true;
}

typedef struct Expansion {
    Pattern pattern;
    const TtExpr *body;
    Loop loop;
    LwScope round;
} Expansion;

static void restore(Expansion *x) {
    for (uint32_t i = 0; i < x->pattern.eaches.count; i++) *x->pattern.eaches.items[i].node = x->pattern.eaches.items[i].before;
}

/* Finds the packs of `repeat body` and opens the first round. After false the tree is as it was. */
static bool begin_expansion(LwFn *f, const TtExpr *e, Expansion *x) {
    const TtVisit visit = {.ctx = &x->pattern, .expr = look_at};
    *x = (Expansion){.pattern = {.f = f}, .body = e->as.unary};
    if (e->kind != TT_E_PACK_EXPAND || !ty_is(e->ty, TY_PACK_EXPANSION)) {
        return bug(f, "something else where an expansion has to be");
    }
    tt_walk_expr(&visit, x->body);
    const Ty *element = own_element(&x->pattern);
    if (!element) return unknown(f, "it is not known which packs an expansion goes over");
    for (uint32_t i = 0; i < x->pattern.eaches.count; i++) if (!find_source(f, &x->pattern.eaches.items[i])) return false;
    x->loop = begin_loop(f, element->as.pack_element.pack, element->as.pack_element.id, NULL);
    x->round = lw_scope(f);
    for (uint32_t i = 0; i < x->pattern.eaches.count; i++) {
        if (open_each(f, &x->pattern, &x->pattern.eaches.items[i], &x->loop)) continue;
        restore(x);
        return false;
    }
    return true;
}

static bool end_expansion(LwFn *f, Expansion *x, bool ok) {
    restore(x);
    if (!ok) return false;
    lw_end_scope(f, x->round);
    end_loop(f, &x->loop);
    return true;
}

/* Fills the elements of `tuple` that expansion number `index` stands for. Their addresses go to `pack`, if there is one, from
 * the element that has the number `pack_index`. */
static bool expand(LwFn *f, const TtExpr *e, IrValue *tuple, uint32_t index, TlPattern pattern, IrValue *pack,
                   uint32_t pack_index) {
    Expansion x;
    LwVal ignored;
    LwWant want = {.use = LW_INTO, .pattern = pattern};
    IrValue *begin = begins_at(f, tuple->ty, index), *in_pack = pack ? begins_at(f, pack->ty, pack_index) : NULL;
    if (!begin_expansion(f, e, &x)) return false;
    const Ty *type = element_type(f, part(tuple->ty, index)->as.inner, x.loop.id);
    if (!ty_known(type) || type != tl_lower(f->cx, x.body->ty, pattern)) {
        return end_expansion(f, &x, unknown(f, "an expansion does not fit what it goes to"));
    }
    want.into = element(f, tuple, shifted(f, begin, x.loop.index), type);
    LwCleanup others = own_elements(f, tuple, index, x.loop.index);
    if (!lw_expr(f, x.body, want, &ignored)) return end_expansion(f, &x, false);
    lw_cleanup_off(f, others);
    if (pack) set_element(f, pack, shifted(f, in_pack, x.loop.index), want.into);
    return end_expansion(f, &x, true);
}

/* The pattern of what an expansion repeats. */
static TlPattern repeated(TlPattern p) {
    if (ty_is(p.orig, TY_PACK_EXPANSION)) p.orig = p.orig->as.inner;
    return p;
}

/* Element `index` of a tuple that is being made. *made destroys what is there now, until somebody turns it off. */
bool lw_expand_into(LwFn *f, const TtExpr *e, IrValue *tuple, uint32_t index, TlPattern pattern, LwCleanup *made) {
    if (!ty_is(tuple->ty, TY_TUPLE) || index >= count_of(tuple->ty) || !ty_is(part(tuple->ty, index), TY_PACK_EXPANSION)) {
        return bug(f, "an expansion where one value has to be");
    }
    if (!expand(f, e, tuple, index, repeated(pattern), NULL, 0)) return false;
    *made = own_elements(f, tuple, index, NULL);
    return true;
}

/* ---- Arguments ---- */

/* `repeat each x` of a parameter that only stays borrowed: the pack is given on as it is. */
static IrValue *given_on(LwFn *f, const TtArg *a, const IrSlotTy *slot) {
    if (slot->conv != IR_PACK_GUARANTEED || a->item_count != 1 || a->items[0]->kind != TT_E_PACK_EXPAND) return NULL;
    const TtExpr *each = a->items[0]->as.unary;
    if (each->kind != TT_E_PACK_EACH || each->as.unary->kind != TT_E_VAR) return NULL;
    const LwVar *var = lw_var(f, each->as.unary->as.ref.decl);
    return var && var->addr && var->addr->ty == slot->ty ? var->addr : NULL;
}

/* The slot tells how an element is held: as a value of a type parameter, or as the type of the argument says. */
static bool pattern_of(LwFn *f, const Ty *formal, const Ty *slot, TlPattern *out) {
    *out = tl_opaque();
    if (tl_lower(f->cx, formal, *out) == slot) return true;
    *out = tl_exact();
    return tl_lower(f->cx, formal, *out) == slot || unknown(f, "an argument has another abstraction than its parameter pack");
}

static bool pack_item(LwFn *f, const TtExpr *item, IrValue *pack, Walk *w, uint32_t index, LwCleanup *made) {
    const Ty *type = part(pack->ty, index);
    TlPattern pattern;
    if (!pattern_of(f, item->ty, type, &pattern)) return false;
    if (item->kind != TT_E_PACK_EXPAND) {
        LwVal ignored;
        LwWant want = {.use = LW_INTO, .into = lw_temp(f, type), .pattern = pattern};
        if (!lw_expr(f, item, want, &ignored)) return false;
        *made = lw_push_destroy_addr(f, want.into);
        set_element(f, pack, shifted(f, walk_to(f, w, index), NULL), want.into);
        return true;
    }
    if (!ty_is(type, TY_PACK_EXPANSION)) return bug(f, "an expansion where one value has to be");
    IrValue *memory = lw_temp(f, ty_tuple(f->cx, &(TyElem){.type = type}, 1));
    if (!expand(f, item, memory, 0, repeated(pattern), pack, index)) return false;
    *made = own_elements(f, memory, 0, NULL);
    return true;
}

/* The arguments for one parameter pack. */
bool lw_pack_arg(LwFn *f, const TtArg *a, const IrSlotTy *slot, LwVal *out) {
    const uint32_t mark = one_mark(f->cx);
    *out = lw_plain(NULL);
    if (a->kind != TT_ARG_PACK || !ty_is(slot->ty, TY_PACK) || slot->ty->as.pack.count != a->item_count) {
        return bug(f, "the arguments for a parameter pack do not fit it");
    }
    if (slot->conv == IR_PACK_INOUT) return todo(f, "a parameter pack that is changed by the callee");
    out->v = given_on(f, a, slot);
    if (out->v) return true;
    IrValue *pack = new_pack(f, slot->ty);
    Walk w = walk_over(slot->ty);
    LwCleanup *made = ONE_NEW_N(f->cx->arena, LwCleanup, a->item_count + 1);
    for (uint32_t i = 0; i < a->item_count; i++) {
        if (!pack_item(f, a->items[i], pack, &w, i, &made[i])) return false;
    }
    *out = lw_plain(pack);
    if (slot->conv == IR_PACK_OWNED) {                       /* the callee takes what is in the memory, which stays ours */
        for (uint32_t i = 0; i < a->item_count; i++) lw_cleanup_off(f, made[i]);
        *out = lw_own_pack(f, pack);
    }
    return one_clean_since(f->cx, mark);
}

/* ---- Nodes ---- */

/* An expansion that nobody collects: `repeat print(each x)`. */
bool lw_expr_pack_expand(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    Expansion x;
    *out = lw_plain(NULL);
    if (want.use != LW_IGNORE) return bug(f, "an expansion where one value has to be");
    if (!begin_expansion(f, e, &x)) return false;
    LwVal ignored;
    return end_expansion(f, &x, lw_expr(f, x.body, lw_want(LW_IGNORE), &ignored));
}

/* Those of an expansion are placeholders while it is lowered. */
bool lw_expr_pack_each(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)e;
    (void)want;
    *out = lw_plain(NULL);
    return todo(f, "a closure that uses an element of a parameter pack");
}

static void go_on(LwFn *f, const LwJump *at) { irb_at(&f->b, at->used ? at->block : NULL); }

/* `for x in repeat pattern`. The iterator of the statement is the expansion; there is no `next`. */
bool lw_for_pack(LwFn *f, const TtStmt *s) {
    Expansion x;
    LwVal element;
    LwJump end = lw_jump_here(f);
    if (!begin_expansion(f, s->as.for_in.make_iterator, &x)) return false;
    LwJump next = lw_jump_here(f);
    next.scope = x.round;
    lw_push_target(f, s, &end, &next);
    bool ok = lw_make(f, x.body, &element) && lw_match(f, s->as.for_in.pat, element, &next);
    restore(&x);
    if (!ok) return false;
    if (irb_reachable(&f->b) && s->as.for_in.where && !lw_test(f, s->as.for_in.where, &next)) return false;
    if (!lw_block(f, s->as.for_in.items, s->as.for_in.count, s->end)) return false;
    lw_pop_target(f);
    lw_go(f, &next, NULL, 0);
    lw_end_scope(f, next.scope);
    go_on(f, &next);
    end_loop(f, &x.loop);
    lw_end_scope(f, end.scope);
    lw_go(f, &end, NULL, 0);
    go_on(f, &end);
    return true;
}
