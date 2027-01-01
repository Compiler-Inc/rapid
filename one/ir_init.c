/*
 * ir_init.c: finds out whether memory is set (RAW to CANONICAL).
 *
 * For each mark_uninit: collect everything that touches the memory, solve "set, unset or either" over the part of the
 * function between the mark and the last use, then look at each use again with the answer. Nothing is changed before all
 * marks have been looked at without a complaint. Then `assign` becomes an initialization or a replacement, destroys lose
 * what is not there, and where two paths disagree a drop flag on the stack tells at run time.
 *
 * The cost of a mark is the size of the part it is alive in.
 */
#include "ir_pass.h"

bool ir_move_pass(IrModule *m, IrFunc *f);

#include <stdlib.h>

/* ---- Refusing ---- */

bool in_refuse(In *in, const IrInst *at, OneWhy why, const char *place, const char *text) {
    return one_refuse_at(in->cx, place, ONE_VERIFY, why, ONE_CAP_BASE, at->loc, "%s", text);
}

/* ---- Marks on boxes ---- */

/* A mark on a box speaks of what is in it, so it is moved to an address of the contents. The function is changed before
 * it is known to be right, but it means the same as before. */
static bool open_boxes(In *in) {
    IrValue **by = NULL;
    for (uint32_t b = 0; b < in->f->blocks.count; b++)
        for (IrInst *i = in->f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_MARK_UNINIT_OP || i->operands[0]->is_addr || !ty_is(i->operands[0]->ty, TY_BUILTIN)) continue;
            IrValue *box = i->operands[0], *r = i->results[0];
            if (!box->def || box->def->op != IR_ALLOC_BOX_OP)
                return IN_REFUSE(in, i, ONE_WHY_UNSUPPORTED, "the box that is marked was made elsewhere");
            if (!by) by = ONE_NEW_N(in->arena, IrValue *, in->f->value_count + 1);
            by[r->id] = box;
            *ONE_PUSH(in->arena, &in->opened) = i;
        }
    if (!by) return true;
    ir_replace_uses(in->f, by);
    for (uint32_t n = 0; n < in->opened.count; n++) {
        IrInst *mark = in->opened.items[n];
        IrValue *r = mark->results[0], *box = mark->operands[0], *home = in_put1(&(InPut){in, mark}, IR_PROJECT_BOX_OP, box, &(IrAttrs){.ty = box->def->at.ty});
        mark->operands[0] = home;
        box->uses--;
        home->uses++;
        r->ty = home->ty;
        r->is_addr = true;
        r->own = IR_NONE;
        in->opened.items[n] = home->def;
    }
    return true;
}

/* The addresses that nothing needs after all. */
static void close_boxes(In *in) {
    for (uint32_t n = 0; n < in->opened.count; n++)
        if (!in->opened.items[n]->results[0]->uses) ir_remove(in->opened.items[n]);
}

/* ---- Who uses what ---- */

typedef struct Use { IrInst *inst; uint32_t operand, order; } Use;

typedef struct Uses {
    uint32_t *first;             /* by value id; the uses of v are items first[v] .. first[v + 1] - 1 */
    Use *items;
    uint32_t *order;             /* by value id: number of the instruction that makes it */
    ONE_VEC(IrInst *) marks, moves;     /* mark_uninit; mark_unresolved_non_copyable_value */
    ONE_VEC(Use) returns;
    bool has_raw;
} Uses;

static void count_uses(In *in, Uses *u) {
    uint32_t order = 0;
    for (uint32_t b = 0; b < in->f->blocks.count; b++)
        for (IrInst *i = in->f->blocks.items[b]->first; i; i = i->next) {
            order++;
            for (uint32_t n = 0; n < i->operand_count; n++) u->first[i->operands[n]->id + 1]++;
            for (uint32_t r = 0; r < i->result_count; r++) u->order[i->results[r]->id] = order;
            if (ir_op_info[i->op].flags & IR_OPF_RAW) u->has_raw = true;
            if (i->op == IR_MARK_UNINIT_OP) *ONE_PUSH(in->arena, &u->marks) = i;
            if (i->op == IR_CHECK_NONCOPYABLE_OP) *ONE_PUSH(in->arena, &u->moves) = i;
            if (i->op == IR_RETURN_OP) *ONE_PUSH(in->arena, &u->returns) = (Use){i, 0, order};
        }
}

static Uses find_uses(In *in) {
    uint32_t n = in->f->value_count, order = 0;
    Uses u = {.first = ONE_NEW_N(in->arena, uint32_t, n + 2), .order = ONE_NEW_N(in->arena, uint32_t, n + 1)};
    count_uses(in, &u);
    if (!u.marks.count) return u;
    for (uint32_t v = 0; v < n; v++) u.first[v + 1] += u.first[v];
    u.items = ONE_NEW_N(in->arena, Use, u.first[n] + 1);
    uint32_t *next = ONE_NEW_N(in->arena, uint32_t, n + 1);
    for (uint32_t b = 0; b < in->f->blocks.count; b++)
        for (IrInst *i = in->f->blocks.items[b]->first; i; i = i->next) {
            order++;
            for (uint32_t k = 0; k < i->operand_count; k++) {
                uint32_t v = i->operands[k]->id;
                u.items[u.first[v] + next[v]++] = (Use){i, k, order};
            }
        }
    return u;
}

/* ---- The tree of elements ---- */

bool in_trivial(In *in, const Ty *lowered) { return tl_class(in->cx, lowered, in->f->generics).trivial; }

static uint32_t add_node(In *in, InMem *mem, const Ty *ty, const Dcl *field, bool let) {
    *ONE_PUSH(in->arena, &mem->nodes) = (InNode){.ty = ty, .field = field, .let = let, .is_tuple = ty_is(ty, TY_TUPLE)};
    return mem->nodes.count - 1;
}

/* Gives numbers to the elements below `n`, taking tuples apart. */
static void number_node(In *in, InMem *mem, uint32_t n) {
    InNode node = mem->nodes.items[n];
    node.first = mem->elements;
    if (node.is_tuple) {
        node.child = mem->nodes.count;
        node.child_count = node.ty->as.tuple.count;
        for (uint32_t i = 0; i < node.child_count; i++) add_node(in, mem, node.ty->as.tuple.elems[i].type, NULL, node.let);
    }
    for (uint32_t i = 0; i < node.child_count; i++) number_node(in, mem, node.child + i);
    if (!node.child_count && !node.is_tuple) mem->elements++;
    node.count = mem->elements - node.first;
    mem->nodes.items[n] = node;
}

static bool add_fields(In *in, InMem *mem, const Ty *self) {
    DclList fields;
    if (!ty_decl(self) || !dcl_fields(in->cx, ty_decl(self), &fields))
        return IN_REFUSE(in, mem->mark, ONE_WHY_UNKNOWN, "the stored properties of self are not known");
    mem->nodes.items[0].child = mem->nodes.count;
    mem->nodes.items[0].child_count = fields.count;
    for (uint32_t i = 0; i < fields.count; i++) {
        const Dcl *d = fields.items[i];
        const Ty *formal = ir_held_type(in->cx, self, d, in->f->generics);
        const Ty *ty = ty_known(formal) ? tl_lower(in->cx, formal, tl_of_decl(in->cx, d)) : formal;
        if (!ty_known(ty) || !tl_class(in->cx, ty, in->f->generics).known)
            return IN_REFUSE(in, mem->mark, ONE_WHY_UNKNOWN, "the type of a stored property is not known");
        id_map_put(&mem->fields, d, add_node(in, mem, ty, d, (d->flags & DCL_F_LET) != 0));
    }
    return true;
}

/* A value with a deinit that is made in this function: once all is set, its end is that deinit, whatever the fields are. */
static bool self_has_deinit(In *in, const InMem *mem) {
    DclList members;
    if (mem->is_class || (mem->kind != IR_UNINIT_ROOT_SELF && mem->kind != IR_UNINIT_DERIVED_SELF)) return false;
    if (!dcl_members(in->cx, ty_decl(mem->nodes.items[0].ty), &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) if (members.items[i]->kind == DCL_DEINIT) return true;
    return false;
}

static void element_facts(In *in, InMem *mem) {
    mem->trivial = ONE_NEW_N(in->arena, bool, mem->elements + 1);
    mem->let = ONE_NEW_N(in->arena, bool, mem->elements + 1);
    mem->flagged = ONE_NEW_N(in->arena, bool, mem->elements + 1);
    mem->flag = ONE_NEW_N(in->arena, IrValue *, mem->elements + 1);
    mem->has_deinit = self_has_deinit(in, mem);
    for (uint32_t n = 0; n < mem->nodes.count; n++) {
        const InNode *node = &mem->nodes.items[n];
        if (node->child_count || node->is_tuple || n == mem->super_node || n == mem->ref_node) continue;
        if (mem->is_class && n == 0) continue;                    /* a class without fields */
        if (node->count != 1) continue;
        mem->trivial[node->first] = !mem->has_deinit && in_trivial(in, node->ty);
        mem->let[node->first] = node->let;
    }
}

static bool build_tree(In *in, InMem *mem) {
    const Ty *ty = mem->mark->results[0]->ty;
    const Dcl *type = ty_decl(ty), *var = mem->mark->at.decl;
    bool self = mem->kind == IR_UNINIT_ROOT_SELF || mem->kind == IR_UNINIT_DERIVED_SELF;
    mem->super_node = mem->ref_node = IN_NONE;
    mem->fields.arena = in->arena;
    mem->is_class = mem->kind != IR_UNINIT_VAR && mem->kind != IR_UNINIT_OUT && ty_is_class(in->cx, ty, in->f->generics);
    if (!tl_class(in->cx, ty, in->f->generics).known) return IN_REFUSE(in, mem->mark, ONE_WHY_UNKNOWN, "how a type is held");
    add_node(in, mem, ty, NULL, mem->kind == IR_UNINIT_VAR && var && (var->flags & DCL_F_LET));
    if (self && (mem->is_class || (type && type->kind == DCL_STRUCT)) && !add_fields(in, mem, ty)) return false;
    if (mem->is_class && !mem->nodes.items[0].child_count) {
        mem->nodes.items[0].is_tuple = false;                     /* no fields: no elements of its own */
    } else {
        number_node(in, mem, 0);
        if (self && !mem->is_class && type && type->kind == DCL_STRUCT && !mem->nodes.items[0].child_count)
            mem->nodes.items[0].count = mem->elements = 0;        /* a struct without fields is complete */
    }
    if (mem->is_class) {
        mem->super_node = add_node(in, mem, ty, NULL, false);
        number_node(in, mem, mem->super_node);
        mem->ref_node = add_node(in, mem, ty, NULL, false);
        number_node(in, mem, mem->ref_node);
    }
    element_facts(in, mem);
    return true;
}

/* ---- Following the memory ---- */

typedef enum Way {
    WAY_MEMORY,          /* address of `node` */
    WAY_INSIDE,          /* address of a part of the element `node` */
    WAY_BUILD,           /* payload of an enum or existential that is being put together */
    WAY_SELF_VAR,        /* address of the variable that holds a class self */
    WAY_SELF,            /* the object itself, owned by the mark */
    WAY_SELF_COPY,       /* the object, borrowed or copied */
    WAY_SELF_TAKEN,      /* the object, moved out of its variable */
    WAY_BOX,             /* the box around the memory */
    WAY_BOX_COPY,
} Way;

/* `copied`: the instruction that made the copy of self behind `value`; none: inst is NULL.
 * `fixed`: it lies in a `let` of a self that another init makes, so nobody may set it here.
 * `changing`: the access that it comes from was begun to change something. */
typedef struct Step { IrValue *value; Way way; uint32_t node; Use copied; bool fixed, changing; } Step;

typedef struct Trace {
    In *in;
    InMem *mem;
    const Uses *uses;
    Use copied;                  /* of the step that is looked at, and so are the next two */
    bool fixed, changing;
    ONE_VEC(Step) todo;
} Trace;

static void follow(Trace *t, IrValue *v, Way way, uint32_t node) { *ONE_PUSH(t->in->arena, &t->todo) = (Step){v, way, node, t->copied, t->fixed, t->changing}; }

/* A copy of self stays what it was when self itself is destroyed, so what counts for it is the moment when it is made. */
static bool follow_copy(Trace *t, const Use *u) {
    if (!t->copied.inst) t->copied = *u;
    follow(t, u->inst->results[0], WAY_SELF_COPY, 0);
    return true;
}

static InEvent *event(Trace *t, const Use *u, InKind kind, uint32_t node) {
    InEvent *e = ONE_PUSH(t->in->arena, &t->mem->events);
    *e = (InEvent){.order = u->order, .kind = kind, .node = node, .inst = u->inst};
    e->value = u->inst->operand_count ? u->inst->operands[u->operand] : NULL;
    return e;
}

static bool note(Trace *t, const Use *u, InKind kind, uint32_t node) { event(t, u, kind, node); return true; }

static bool note_whole(Trace *t, const Use *u) { return note(t, t->copied.inst ? &t->copied : u, IN_WHOLE, 0); }

static bool note_edge(Trace *t, const Use *u, uint32_t node) { event(t, u, IN_INIT, node)->on_edge = true; return true; }

static bool not_translated(Trace *t, const Use *u, const char *text) { return IN_REFUSE(t->in, u->inst, ONE_WHY_UNSUPPORTED, text); }

/* A `let` takes its first value and no other change, neither as a whole nor in a part. */
static bool is_constant(const Trace *t, uint32_t node) { return t->fixed || t->mem->nodes.items[node].let; }

/* What the type checker leaves to us: a property or an index of a constant, set by its accessor. */
static bool changes_constant(Trace *t, const Use *u, uint32_t node) {
    const IrInst *callee = ir_is_apply(u->inst) ? u->inst->operands[0]->def : NULL;
    const Dcl *d = !callee ? NULL : callee->op == IR_FUNCTION_REF_OP ? callee->at.func->decl : callee->at.decl;
    const char *constant = in_name_of(t->in, t->mem, node);
    if (d && d->kind == DCL_ACCESSOR) d = d->parent;
    if (d && d->kind == DCL_SUBSCRIPT)
        return in_source(t->in, u->inst, one_printf(t->in->arena, "cannot mutate subscript of immutable value '%s'", constant));
    if (d && d->kind == DCL_VAR)
        return in_source(t->in, u->inst, one_printf(t->in->arena, "cannot mutate property '%.*s' of immutable value '%s'",
                                                    (int)d->name.len, d->name.ptr, constant));
    return in_source(t->in, u->inst, one_printf(t->in->arena, "immutable value '%s' may only be initialized once", constant));
}

/* Memory given to a call. */
static bool call_operand(Trace *t, const Use *u, uint32_t node) {
    const IrSig *sig = ir_call_sig(t->in->cx, u->inst, t->in->f->generics);
    const IrSlotTy *slot = sig && u->operand ? ir_arg_slot(sig, u->operand - 1) : NULL;
    if (!slot) return IN_REFUSE(t->in, u->inst, ONE_WHY_BUG, "a call does not match its signature");
    if (sig->error == slot) return not_translated(t, u, "an error is written to marked memory");
    switch (slot->conv) {
    case IR_INDIRECT_OUT: return u->inst->op == IR_TRY_APPLY_OP ? note_edge(t, u, node) : note(t, u, IN_INIT, node);
    case IR_INDIRECT_IN: return note(t, u, IN_TAKE, node);
    case IR_INDIRECT_INOUT: return is_constant(t, node) ? changes_constant(t, u, node) : note(t, u, IN_LENT, node);
    default: return note(t, u, IN_READ, node);
    }
}

static bool ends_nothing(IrOp op) {
    return op == IR_END_ACCESS_OP || op == IR_DEALLOC_STACK_OP || op == IR_DEBUG_VALUE_OP || op == IR_END_BORROW_OP ||
           op == IR_FIX_LIFETIME_OP || op == IR_MARK_UNINIT_OP;
}

static uint32_t child_node(const InMem *mem, uint32_t node, const IrInst *i) {
    const InNode *n = &mem->nodes.items[node];
    if (i->op == IR_TUPLE_ELEMENT_ADDR_OP) return n->is_tuple && i->at.index < n->child_count ? n->child + i->at.index : IN_NONE;
    return node == 0 && n->child_count && !n->is_tuple ? id_map_get(&mem->fields, i->at.decl) : IN_NONE;
}

/* ---- Looking into autoclosures ----
 * Measured on the reference compiler: `a ?? b`, `a && b` and every other autoclosure need only what they read, as if it
 * stood in the init itself: a property that is set, or an element of a tuple. All else needs everything: a computed
 * property, a method, a closure written with braces, also one inside of an autoclosure. */

/* The function behind a closure that is an autoclosure, and its parameter for what this operand captures. */
static const IrFunc *autoclosure_of(const IrInst *closure, uint32_t operand, IrValue **param) {
    const IrInst *ref = closure->op == IR_PARTIAL_APPLY_OP ? closure->operands[0]->def : NULL;
    const IrFunc *f = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!f || !f->is_autoclosure || f->is_declaration || !f->blocks.count) return NULL;
    const IrBlock *entry = f->blocks.items[0];
    const uint32_t behind = closure->operand_count - operand;            /* the captures are the last parameters */
    if (operand < ir_first_capture(closure) || behind > entry->params.count) return NULL;
    *param = entry->params.items[entry->params.count - behind];
    const IrValue *given = closure->operands[operand];
    return (*param)->ty == given->ty && (*param)->is_addr == given->is_addr ? f : NULL;
}

typedef enum Peeked { PEEK_ALL, PEEK_NOTHING, PEEK_RESULT, PEEK_REF, PEEK_SUPER } Peeked;

/* What an instruction in an autoclosure needs of the place or object `s`: all of it, nothing, what its result is used
 * for (then `s` becomes that), or that the object is there, or its superclass is set. */
static Peeked peek(const InMem *mem, const IrInst *i, Step *s) {
    const bool passes_on = i->op == IR_COPY_VALUE_OP || i->op == IR_BEGIN_BORROW_OP || i->op == IR_MOVE_VALUE_OP;
    if (ends_nothing(i->op) || i->op == IR_DESTROY_VALUE_OP) return PEEK_NOTHING;
    switch (s->way) {
    case WAY_MEMORY: {
        if (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_CHECK_NONCOPYABLE_OP) return PEEK_RESULT;
        if (i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_TUPLE_ELEMENT_ADDR_OP) return PEEK_ALL;
        const uint32_t child = child_node(mem, s->node, i);
        if (child == IN_NONE) return PEEK_ALL;
        s->node = child;
        return PEEK_RESULT;
    }
    case WAY_SELF_VAR:
        if (i->op == IR_BEGIN_ACCESS_OP) return PEEK_RESULT;
        if (i->op != IR_LOAD_BORROW_OP && (i->op != IR_LOAD_OP || (i->at.flags & IR_F_TAKE))) return PEEK_ALL;
        s->way = WAY_SELF_COPY;
        return PEEK_REF;
    case WAY_SELF_COPY: {
        if (passes_on || i->op == IR_UPCAST_OP || i->op == IR_UNCHECKED_REF_CAST_OP) return PEEK_RESULT;
        if (i->op == IR_VALUE_METATYPE_OP) return PEEK_NOTHING;
        if (i->op != IR_REF_ELEMENT_ADDR_OP) return PEEK_ALL;
        const uint32_t node = id_map_get(&mem->fields, i->at.decl);
        if (node == ID_MAP_NONE) return PEEK_SUPER;
        *s = (Step){.way = WAY_MEMORY, .node = node};
        return PEEK_RESULT;
    }
    case WAY_BOX_COPY:
        if (passes_on) return PEEK_RESULT;
        if (i->op != IR_PROJECT_BOX_OP) return PEEK_ALL;
        s->way = mem->is_class ? WAY_SELF_VAR : WAY_MEMORY;
        return PEEK_RESULT;
    default: return PEEK_ALL;
    }
}

typedef struct Capture { const IrFunc *f; IrValue *param; Way way; uint32_t node; } Capture;

/* The captured place and all that is made of it, by the number of the value; `value` is NULL for everything else. */
static Step *known_in(const Trace *t, const Capture *c) {
    Step *known = ONE_NEW_N(t->in->arena, Step, c->f->value_count + 1);
    known[c->param->id] = (Step){.value = c->param, .way = c->way, .node = c->node};
    for (bool more = true; more;) {                              /* again only if a block stands before one that it needs */
        more = false;
        for (uint32_t b = 0; b < c->f->blocks.count; b++)
            for (const IrInst *i = c->f->blocks.items[b]->first; i; i = i->next)
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    Step s = known[i->operands[k]->id];
                    IrValue *made = s.value && i->result_count ? i->results[0] : NULL;
                    if (!made || known[made->id].value) continue;
                    const Peeked p = peek(t->mem, i, &s);
                    if (p != PEEK_RESULT && p != PEEK_REF) continue;
                    s.value = made;
                    known[made->id] = s;
                    more = true;
                }
    }
    return known;
}

/* A closure looks at memory or at self, now or as long as it lives. */
static bool looked_at(Trace *t, const Use *u, Way way, uint32_t node) {
    ONE_VEC(Capture) todo = {0};
    Capture c = {.way = way, .node = node};
    const bool whole = t->mem->is_class && way != WAY_MEMORY;
    if (!(c.f = autoclosure_of(u->inst, u->operand, &c.param))) return whole ? note_whole(t, u) : note(t, u, IN_READ, node);
    *ONE_PUSH(t->in->arena, &todo) = c;
    while (todo.count) {
        c = todo.items[--todo.count];
        const Step *known = known_in(t, &c);
        for (uint32_t b = 0; b < c.f->blocks.count; b++)
            for (const IrInst *i = c.f->blocks.items[b]->first; i; i = i->next)
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    Step s = known[i->operands[k]->id];
                    if (!s.value) continue;
                    const Capture at = {.way = s.way, .node = s.node};
                    const Peeked p = peek(t->mem, i, &s);
                    if (p == PEEK_REF || p == PEEK_SUPER) note(t, u, IN_READ, p == PEEK_REF ? t->mem->ref_node : t->mem->super_node);
                    if (p != PEEK_ALL) continue;
                    Capture inner = at;
                    if ((inner.f = autoclosure_of(i, k, &inner.param))) *ONE_PUSH(t->in->arena, &todo) = inner;
                    else if (t->mem->is_class && at.way != WAY_MEMORY) note_whole(t, u);
                    else note(t, u, IN_READ, at.node);
                }
    }
    return true;
}

static bool captured(Trace *t, const Use *u, uint32_t node) {
    const IrSlotTy *slot = ir_capture_operand(t->in->cx, u->inst, u->operand, t->in->f->generics);
    if (!slot) return IN_REFUSE(t->in, u->inst, ONE_WHY_BUG, "a closure does not match its signature");
    return ir_takes_capture(u->inst, slot) ? note(t, u, IN_TAKE, node) : looked_at(t, u, WAY_MEMORY, node);
}

static bool cast_operand(Trace *t, const Use *u, uint32_t node) {
    bool branch = u->inst->op == IR_CHECKED_CAST_ADDR_BR_OP;
    if (u->operand == 1) return branch ? note_edge(t, u, node) : note(t, u, IN_INIT, node);
    if (!branch || u->inst->at.number == IR_CAST_TAKE_ALWAYS) return note(t, u, IN_TAKE, node);
    if (u->inst->at.number == IR_CAST_COPY) return note(t, u, IN_READ, node);
    return not_translated(t, u, "a cast takes marked memory only if it succeeds");
}

static bool accessor_operand(Trace *t, const Use *u) {
    DclStorage *s = ONE_NEW(t->in->arena, DclStorage);
    if (!dcl_storage(t->in->cx, u->inst->at.decl, s)) return IN_REFUSE(t->in, u->inst, ONE_WHY_UNKNOWN, "a property with an init accessor");
    event(t, u, IN_ACCESSOR, 0)->storage = s;
    return true;
}

static void enter_field(Trace *t, const Dcl *field) {
    if (t->mem->kind == IR_UNINIT_DELEGATING_SELF && field && (field->flags & DCL_F_LET)) t->fixed = true;
}

static void begin_access(Trace *t, const IrInst *i, Way way, uint32_t node) {
    t->changing = i->at.number == IR_ACCESS_MODIFY;
    follow(t, i->results[0], way, node);
}

static bool part_of(Trace *t, const Use *u, uint32_t node) {
    if (u->inst->op == IR_STRUCT_ELEMENT_ADDR_OP) enter_field(t, u->inst->at.decl);
    uint32_t child = child_node(t->mem, node, u->inst);
    follow(t, u->inst->results[0], child == IN_NONE ? WAY_INSIDE : WAY_MEMORY, child == IN_NONE ? node : child);
    return true;
}

/* An address projected from a complete value stays part of it. This includes an in-place enum payload.
 * Follow it so a later operation cannot take just that part. */
static bool read_use(Trace *t, const Use *u, uint32_t node) {
    if (u->inst->op == IR_ADDRESS_TO_POINTER_OP && t->changing && is_constant(t, node)) return changes_constant(t, u, node);
    if (u->inst->op == IR_BEGIN_ACCESS_OP) t->changing = u->inst->at.number == IR_ACCESS_MODIFY;
    for (uint32_t r = 0; r < u->inst->result_count; r++)
        if (u->inst->results[r]->is_addr) follow(t, u->inst->results[r], WAY_INSIDE, node);
    return note(t, u, IN_READ, node);
}

static bool memory_use(Trace *t, const Use *u, uint32_t node) {
    IrInst *i = u->inst;
    uint32_t f = i->at.flags;
    if (i->op != IR_DEALLOC_STACK_OP && i->op != IR_FIX_LIFETIME_OP && ends_nothing(i->op)) return true;
    switch (i->op) {
    case IR_LOAD_OP: case IR_LOAD_REF_OP: return note(t, u, f & IR_F_TAKE ? IN_TAKE : IN_READ, node);
    case IR_ASSIGN_OP: return note(t, u, IN_ASSIGN, node);
    case IR_STORE_OP: case IR_STORE_REF_OP: return note(t, u, f & IR_F_INIT ? IN_INIT : IN_ASSIGN, node);
    case IR_COPY_ADDR_OP:
        if (u->operand == 0) return note(t, u, f & IR_F_TAKE ? IN_TAKE : IN_READ, node);
        return note(t, u, f & IR_F_INIT ? IN_INIT : IN_ASSIGN, node);
    case IR_DESTROY_ADDR_OP: return note(t, u, IN_DESTROY, node);
    case IR_DEALLOC_STACK_OP: return note(t, u, IN_GONE, node);
    case IR_BEGIN_ACCESS_OP: begin_access(t, i, WAY_MEMORY, node); return true;
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP: return part_of(t, u, node);
    case IR_INIT_ENUM_DATA_ADDR_OP: follow(t, i->results[0], WAY_BUILD, node); return true;
    case IR_INJECT_ENUM_ADDR_OP: return note(t, u, IN_INIT, node);
    case IR_INIT_EXISTENTIAL_ADDR_OP: follow(t, i->results[0], WAY_BUILD, node); return note(t, u, IN_INIT, node);
    case IR_DEINIT_EXISTENTIAL_ADDR_OP: return note(t, u, IN_TAKE, node);
    case IR_TAKE_ENUM_DATA_ADDR_OP: return not_translated(t, u, "a payload is taken in place out of marked memory");
    case IR_GET_CONTINUATION_OP: return not_translated(t, u, "a continuation writes to marked memory");
    case IR_APPLY_OP: case IR_TRY_APPLY_OP: case IR_BEGIN_APPLY_OP: return call_operand(t, u, node);
    case IR_PARTIAL_APPLY_OP: return captured(t, u, node);
    case IR_UNCONDITIONAL_CAST_OP: case IR_CHECKED_CAST_ADDR_BR_OP: return cast_operand(t, u, node);
    case IR_ASSIGN_OR_INIT_OP: return u->operand ? accessor_operand(t, u) : note(t, u, IN_TAKE, node);
    default: return read_use(t, u, node);
    }
}

/* The use is an argument of a call that is passed so. */
static bool slot_of(const Trace *t, const Use *u, IrConv conv) {
    const IrSig *sig = ir_is_apply(u->inst) && u->operand ? ir_call_sig(t->in->cx, u->inst, t->in->f->generics) : NULL;
    const IrSlotTy *slot = sig ? ir_arg_slot(sig, u->operand - 1) : NULL;
    return slot && slot->conv == conv;
}

/* A value is put there, from an object, from other memory or by a call. */
static bool is_target(const Trace *t, const Use *u) {
    switch (u->inst->op) {
    case IR_ASSIGN_OP: case IR_STORE_OP: case IR_STORE_REF_OP: case IR_COPY_ADDR_OP: return u->operand == 1;
    default: return slot_of(t, u, IR_INDIRECT_OUT);
    }
}

static bool inside_use(Trace *t, const Use *u, uint32_t node) {
    if (ends_nothing(u->inst->op)) return true;
    if (is_constant(t, node) && (is_target(t, u) || slot_of(t, u, IR_INDIRECT_INOUT)))
        return t->fixed ? in_say_delegated(t->in, u->inst, u->inst->operands[u->operand]) : changes_constant(t, u, node);
    if (ir_fills_or_empties(t->in->cx, u->inst, u->operand, t->in->f->generics))
        return not_translated(t, u, "a part of a value is filled or emptied by itself");
    return read_use(t, u, node);
}

static bool build_use(Trace *t, const Use *u, uint32_t node) {
    for (uint32_t r = 0; r < u->inst->result_count; r++)
        if (u->inst->results[r]->is_addr) follow(t, u->inst->results[r], WAY_BUILD, node);
    return true;
}

static bool box_use(Trace *t, const Use *u, Way way) {
    IrInst *i = u->inst;
    switch (i->op) {
    case IR_BEGIN_BORROW_OP: case IR_COPY_VALUE_OP: follow(t, i->results[0], WAY_BOX_COPY, 0); return true;
    case IR_MOVE_VALUE_OP: follow(t, i->results[0], way, 0); return true;
    case IR_PROJECT_BOX_OP:
        if (i->results[0] != t->mem->mark->operands[0]) follow(t, i->results[0], t->mem->is_class ? WAY_SELF_VAR : WAY_MEMORY, 0);
        return true;
    case IR_DESTROY_VALUE_OP: return way == WAY_BOX_COPY || note(t, u, t->mem->is_class ? IN_DESTROY_SELF : IN_DESTROY_BOX, 0);
    case IR_DEALLOC_BOX_OP: case IR_END_BORROW_OP: case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP: return true;
    /* One that escapes may not hold the self of a struct at all, so there it is not looked into. */
    case IR_PARTIAL_APPLY_OP: if (t->mem->is_class) return looked_at(t, u, WAY_BOX_COPY, 0);
    /* fallthrough */
    default: return note(t, u, t->mem->is_class ? IN_WHOLE : IN_READ, 0);
    }
}

/* ---- Following a class self ---- */

/* The bare object as it comes in or is allocated, before any init has run on it. */
static bool is_bare_self(const In *in, const IrValue *v) {
    while (v->def && v->def->operand_count && (v->def->op == IR_UPCAST_OP || v->def->op == IR_UNCHECKED_REF_CAST_OP || v->def->op == IR_MOVE_VALUE_OP))
        v = v->def->operands[0];
    if (v->def) return v->def->op == IR_ALLOC_REF_OP || v->def->op == IR_ALLOC_REF_DYNAMIC_OP;
    return v->block == in->f->blocks.items[0];
}

static bool self_var_use(Trace *t, const Use *u) {
    IrInst *i = u->inst;
    uint32_t ref = t->mem->ref_node;
    if (in_asks_isolation(i)) return note(t, u, IN_ISOLATION, 0);
    if (ends_nothing(i->op)) return true;
    switch (i->op) {
    case IR_BEGIN_ACCESS_OP: begin_access(t, i, WAY_SELF_VAR, 0); return true;
    case IR_LOAD_BORROW_OP: follow(t, i->results[0], WAY_SELF_COPY, 0); return note(t, u, IN_READ, ref);
    case IR_LOAD_OP:
        if (!(i->at.flags & IR_F_TAKE)) return follow_copy(t, u) && note(t, u, IN_READ, ref);
        follow(t, i->results[0], WAY_SELF_TAKEN, 0);
        return note(t, u, IN_TAKE_SELF, ref);
    case IR_STORE_OP: case IR_ASSIGN_OP: return note(t, u, is_bare_self(t->in, i->operands[0]) ? IN_FIRST_SELF : IN_GIVEN_SELF, ref);
    case IR_DESTROY_ADDR_OP: return note(t, u, IN_DESTROY_SELF, 0);
    case IR_PARTIAL_APPLY_OP: return looked_at(t, u, WAY_SELF_VAR, 0);
    default: return note(t, u, IN_WHOLE, 0);
    }
}

static const Dcl *callee_decl(const IrInst *call) {
    const IrInst *d = call->operands[0]->def;
    if (!d) return NULL;
    if (d->op == IR_FUNCTION_REF_OP) return d->at.func->decl;
    return d->op == IR_CLASS_METHOD_OP || d->op == IR_SUPER_METHOD_OP || d->op == IR_OBJC_METHOD_OP || d->op == IR_OBJC_SUPER_METHOD_OP
               ? d->at.decl : NULL;
}

static bool is_init(const Dcl *d) { return d && d->kind == DCL_INIT; }

/* The init that a class init hands its object to. A function that was read from a text may not know its declaration; then
 * it is one that takes the object as its self and gives an object of that type back. */
static bool is_init_call(Trace *t, const IrInst *call) {
    const Dcl *callee = callee_decl(call);
    if (callee) return is_init(callee);
    const IrSig *sig = ir_call_sig(t->in->cx, call, t->in->f->generics);
    if (!sig || sig->rep != IR_REP_METHOD || !sig->param_count || sig->result_count != 1) return false;
    const IrSlotTy *self = &sig->params[sig->param_count - 1], *made = &sig->results[0];
    if (self->conv != IR_IN_OWNED || made->conv != IR_OUT_OWNED) return false;
    return made->ty == self->ty || ty_wrapped(t->in->cx, made->ty) == self->ty;
}

static bool self_property(Trace *t, const Use *u) {
    uint32_t node = id_map_get(&t->mem->fields, u->inst->at.decl);
    if (node == ID_MAP_NONE) note(t, u, IN_READ, t->mem->super_node);            /* inherited, or self.init was called */
    enter_field(t, u->inst->at.decl);
    follow(t, u->inst->results[0], node == ID_MAP_NONE ? WAY_INSIDE : WAY_MEMORY, node == ID_MAP_NONE ? t->mem->super_node : node);
    return true;
}

static bool self_use(Trace *t, const Use *u, Way way) {
    IrInst *i = u->inst;
    if (in_asks_isolation(i)) return note(t, u, IN_ISOLATION, 0);
    switch (i->op) {
    case IR_COPY_VALUE_OP: return follow_copy(t, u);
    case IR_BEGIN_BORROW_OP: follow(t, i->results[0], WAY_SELF_COPY, 0); return true;
    case IR_MOVE_VALUE_OP: case IR_UPCAST_OP: case IR_UNCHECKED_REF_CAST_OP: follow(t, i->results[0], way, 0); return true;
    case IR_END_BORROW_OP: case IR_DEBUG_VALUE_OP: case IR_VALUE_METATYPE_OP: case IR_FIX_LIFETIME_OP: return true;
    case IR_CLASS_METHOD_OP: case IR_SUPER_METHOD_OP: case IR_OBJC_METHOD_OP: case IR_OBJC_SUPER_METHOD_OP:
        return is_init(i->at.decl) || note_whole(t, u);
    case IR_REF_ELEMENT_ADDR_OP: return self_property(t, u);
    case IR_DESTROY_VALUE_OP:
        if (way == WAY_SELF) return note(t, u, IN_DESTROY_SELF, 0);
        return way == WAY_SELF_COPY || not_translated(t, u, "self is destroyed after it was moved out of its variable");
    case IR_ASSIGN_OR_INIT_OP: return u->operand ? accessor_operand(t, u) : note_whole(t, u);
    case IR_APPLY_OP: case IR_TRY_APPLY_OP:
        if (way == WAY_SELF_TAKEN && u->operand + 1 == i->operand_count && is_init_call(t, i)) return note(t, u, IN_SELF_CALL, 0);
        return note_whole(t, u);
    case IR_PARTIAL_APPLY_OP: return way == WAY_SELF_TAKEN ? note_whole(t, u) : looked_at(t, u, WAY_SELF_COPY, 0);
    default: return note_whole(t, u);
    }
}

/* ---- Everything that touches one mark ---- */

/* The allocation behind an address, and the box it is in. */
static bool follow_origin(Trace *t) {
    IrValue *x = t->mem->mark->operands[0];
    Way way = t->mem->is_class ? WAY_SELF_VAR : WAY_MEMORY;
    if (!x->is_addr || !x->def) return true;
    if (x->def->op == IR_ALLOC_STACK_OP) follow(t, x, way, 0);
    if (x->def->op != IR_PROJECT_BOX_OP) return true;
    IrValue *box = x->def->operands[0];
    while (box->def && (box->def->op == IR_BEGIN_BORROW_OP || box->def->op == IR_MOVE_VALUE_OP)) box = box->def->operands[0];
    follow(t, box, box->own == IR_OWNED ? WAY_BOX : WAY_BOX_COPY, 0);
    return true;
}

static bool one_use_of(Trace *t, const Use *u, const Step *s) {
    /* A `defer` takes the whole variable by reference, so all of it has to be set when it runs, also what it sets itself. */
    const bool aside = t->in->f->defers.count && in_defer(t->in, t->mem, u->inst->loc);
    const uint32_t first = t->mem->events.count;
    if (aside && s->way != WAY_BOX && s->way != WAY_BOX_COPY && !ends_nothing(u->inst->op) && u->inst->op != IR_DESTROY_ADDR_OP)
        note(t, u, t->mem->is_class ? IN_WHOLE : IN_READ, 0);
    bool ok = false;
    switch (s->way) {
    case WAY_MEMORY: ok = memory_use(t, u, s->node); break;
    case WAY_INSIDE: ok = inside_use(t, u, s->node); break;
    case WAY_BUILD: ok = build_use(t, u, s->node); break;
    case WAY_SELF_VAR: ok = self_var_use(t, u); break;
    case WAY_BOX: case WAY_BOX_COPY: ok = box_use(t, u, s->way); break;
    default: ok = self_use(t, u, s->way); break;
    }
    for (uint32_t i = first; i < t->mem->events.count; i++) t->mem->events.items[i].aside = aside;
    return ok;
}

static int by_order(const void *a, const void *b) {
    const InEvent *x = a, *y = b;
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    return (int)x->kind - (int)y->kind;
}

static bool collect(In *in, InMem *mem, const Uses *uses) {
    bool ok = true;
    Trace t = {.in = in, .mem = mem, .uses = uses};
    IrValue *v = mem->mark->results[0];
    Use start = {mem->mark, 0, uses->order[v->id]};
    note(&t, &start, IN_START, 0);
    follow(&t, v, !mem->is_class ? WAY_MEMORY : v->is_addr ? WAY_SELF_VAR : WAY_SELF, 0);
    follow_origin(&t);
    while (t.todo.count) {
        Step s = t.todo.items[--t.todo.count];
        for (uint32_t n = uses->first[s.value->id]; n < uses->first[s.value->id + 1]; n++) {
            t.copied = s.copied;
            t.fixed = s.fixed;
            t.changing = s.changing;
            in->is_wrong = false;
            if (one_use_of(&t, &uses->items[n], &s)) continue;
            if (!in->is_wrong) return false;
            ok = false;
        }
    }
    if (mem->kind == IR_UNINIT_OUT)
        for (uint32_t r = 0; r < uses->returns.count; r++) note(&t, &uses->returns.items[r], IN_READ, 0);
    qsort(mem->events.items, mem->events.count, sizeof *mem->events.items, by_order);
    return ok;
}

/* ---- Looking at each event with the answer ---- */

static bool all_are(const uint8_t *state, uint32_t first, uint32_t count, uint8_t what) {
    for (uint32_t e = first; e < first + count; e++) if (state[e] != what) return false;
    return true;
}

static const uint8_t *keep(In *in, const uint8_t *state, uint32_t first, uint32_t count) {
    uint8_t *copy = ONE_NEW_N(in->arena, uint8_t, count + 1);
    for (uint32_t e = 0; e < count; e++) copy[e] = state[first + e];
    return copy;
}

/* What an assignment finds, looking only at elements that need to be destroyed. */
typedef enum Found { FOUND_NOTHING, FOUND_ALL, FOUND_SOME } Found;
static Found found(const InMem *mem, const InNode *n, const uint8_t *before) {
    bool set = false, unset = false;
    for (uint32_t e = 0; e < n->count; e++) {
        if (mem->trivial[n->first + e]) continue;
        set |= (before[e] & IN_SET) != 0;
        unset |= (before[e] & IN_UNSET) != 0;
    }
    return !set ? FOUND_NOTHING : unset ? FOUND_SOME : FOUND_ALL;
}

static bool needs_flags(const InMem *mem, const InNode *n, const uint8_t *before) {
    for (uint32_t e = 0; e < n->count; e++)
        if (before[e] == IN_EITHER && !mem->trivial[n->first + e]) return true;
    return false;
}

static void want_flags(InMem *mem, uint32_t first, uint32_t count, const uint8_t *before, bool trivial_too) {
    for (uint32_t e = 0; e < count; e++)
        if (before[e] == IN_EITHER && (trivial_too || !mem->trivial[first + e])) mem->flagged[first + e] = true;
}

/* No flag remembers at run time whether there is a value that cannot be copied. */
static bool is_for_certain(In *in, const InMem *mem, const InEvent *e, const InNode *n) {
    if (tl_class(in->cx, mem->nodes.items[0].ty, in->f->generics).copyable || !memchr(e->before, IN_EITHER, n->count)) return true;
    return in_source(in, e->inst, "a value that cannot be copied is set on some paths only");
}

static bool check_assign(In *in, InMem *mem, InEvent *e, const uint8_t *state) {
    const InNode *n = &mem->nodes.items[e->node];
    for (uint32_t k = n->first; k < n->first + n->count; k++)
        if (mem->let[k] && state[k] != IN_UNSET) return in_say_twice(in, mem, e, k);
    e->before = keep(in, state, n->first, n->count);
    if (found(mem, n, e->before) == FOUND_SOME) want_flags(mem, n->first, n->count, e->before, false);
    return in_trivial(in, n->ty) || is_for_certain(in, mem, e, n);       /* a number is written over whatever is there */
}

static bool check_destroy(In *in, InMem *mem, InEvent *e, const uint8_t *state) {
    const InNode *n = &mem->nodes.items[e->node];
    e->before = keep(in, state, n->first, n->count);
    if (e->kind == IN_DESTROY && !is_for_certain(in, mem, e, n)) return false;
    want_flags(mem, n->first, n->count, e->before, false);
    return true;
}

static bool check_destroy_self(In *in, InMem *mem, InEvent *e, const uint8_t *state) {
    e->before = keep(in, state, 0, mem->elements);
    if (!in_self_is_static(mem, e)) want_flags(mem, 0, mem->elements, e->before, true);
    return true;
}

static bool check_init(In *in, const InMem *mem, const InEvent *e, const uint8_t *state) {
    const InNode *n = &mem->nodes.items[e->node];
    for (uint32_t k = n->first; k < n->first + n->count; k++)
        if (!mem->trivial[k] && state[k] != IN_UNSET) return IN_REFUSE(in, e->inst, ONE_WHY_BUG, "memory is initialized that may be set already");
    return true;
}

/* An init that hands over to another one may do so again: the object that it got back is initialized once more. */
static bool check_self_call(In *in, const InMem *mem, const InEvent *e, const uint8_t *state) {
    const InNode *fields = &mem->nodes.items[0];
    const bool again = state[mem->nodes.items[mem->super_node].first] != IN_UNSET;
    if (again && mem->kind != IR_UNINIT_DELEGATING_SELF) return in_say_self_twice(in, e);
    if (mem->kind != IR_UNINIT_DELEGATING_SELF && !all_are(state, fields->first, fields->count, IN_SET))
        return in_say_super_early(in, mem, e, state);
    return true;
}

/* Measured on the reference compiler: the setter runs only where all of self is set for certain. Anywhere else it is the
 * init accessor, and what it sets is destroyed first if it is set already. */
static bool check_accessor(In *in, InMem *mem, InEvent *e, const uint8_t *state) {
    const DclStorage *s = e->storage;
    if (all_are(state, 0, mem->elements, IN_SET)) return true;
    for (uint32_t i = 0; i < s->accesses.count; i++) {
        uint32_t node = id_map_get(&mem->fields, s->accesses.items[i]);
        if (node == ID_MAP_NONE) return IN_REFUSE(in, e->inst, ONE_WHY_UNKNOWN, "a property that an init accessor reads");
        if (!all_are(state, mem->nodes.items[node].first, mem->nodes.items[node].count, IN_SET))
            return in_source(in, e->inst, "an init accessor reads a property that is not set");
    }
    e->before = keep(in, state, 0, mem->elements);
    for (uint32_t i = 0; i < s->initializes.count; i++) {
        const uint32_t node = id_map_get(&mem->fields, s->initializes.items[i]);
        const InNode *n = node == ID_MAP_NONE ? NULL : &mem->nodes.items[node];
        for (uint32_t k = n ? n->first : 0; n && k < n->first + n->count; k++)
            if (mem->let[k] && state[k] != IN_UNSET) return in_say_twice(in, mem, e, k);
        if (n && found(mem, n, e->before + n->first) == FOUND_SOME) want_flags(mem, n->first, n->count, e->before + n->first, false);
    }
    return true;
}

/* self.init may have made an object of its own. What the variable held goes away: a whole object, or one that no init has run on. */
static bool check_given_self(In *in, InMem *mem, InEvent *e, const uint8_t *state) {
    if (mem->kind != IR_UNINIT_DELEGATING_SELF) return check_init(in, mem, e, state);
    if (state[mem->nodes.items[mem->ref_node].first] == IN_UNSET) return true;
    return check_destroy_self(in, mem, e, state);
}

static bool check_gone(In *in, const InMem *mem, const InEvent *e, const uint8_t *state) {
    for (uint32_t k = 0; k < mem->elements; k++)
        if ((state[k] & IN_SET) && !mem->trivial[k]) return IN_REFUSE(in, e->inst, ONE_WHY_BUG, "memory is given back that still holds something");
    return true;
}

static bool check(In *in, InMem *mem, InEvent *e, const uint8_t *state) {
    const InNode *n = &mem->nodes.items[e->node];
    switch (e->kind) {
    case IN_START: return true;
    case IN_ISOLATION: e->before = keep(in, state, 0, mem->elements); return true;
    case IN_READ: case IN_LENT: case IN_TAKE: case IN_TAKE_SELF: return all_are(state, n->first, n->count, IN_SET) || in_say_unset(in, mem, e, state);
    case IN_WHOLE: return all_are(state, 0, mem->elements, IN_SET) || in_say_unset(in, mem, e, state);
    case IN_SELF_CALL: return check_self_call(in, mem, e, state);
    case IN_DESTROY: case IN_DESTROY_BOX: return check_destroy(in, mem, e, state);
    case IN_DESTROY_SELF: return check_destroy_self(in, mem, e, state);
    case IN_ACCESSOR: return check_accessor(in, mem, e, state);
    case IN_GONE: return check_gone(in, mem, e, state);
    case IN_INIT: case IN_FIRST_SELF: return check_init(in, mem, e, state);
    case IN_GIVEN_SELF: return check_given_self(in, mem, e, state);
    case IN_ASSIGN: return check_assign(in, mem, e, state);
    }
    return true;
}

/* All faults of the program are said; behind anything else that goes wrong nothing can be trusted. */
static bool look_again(In *in, InMem *mem, const InSolve *s, uint8_t *state) {
    bool ok = true;
    for (uint32_t n = 0; n < s->parts.count; n++) {
        const InPart *p = &s->parts.items[n];
        if (!p->count || !p->in[mem->elements]) continue;         /* no path leads there from the mark */
        for (uint32_t e = 0; e < mem->elements; e++) state[e] = p->in[e];
        for (uint32_t e = p->first; in_part_has(mem, p, e); e++) {
            InEvent *ev = &mem->events.items[e];
            bool complete = mem->wants_hop && ev->kind != IN_START && all_are(state, 0, mem->elements, IN_SET);
            in->is_wrong = false;
            if (!check(in, mem, ev, state)) {
                if (!in->is_wrong) return false;
                ok = false;
            }
            in_effect(mem, ev, state);
            ev->completes = mem->wants_hop && !complete && all_are(state, 0, mem->elements, IN_SET);
        }
    }
    return ok;
}

static bool ends_in_throw(const In *in, const IrBlock *b) {
    for (uint32_t n = in->f->block_count; n && b->last && b->last->op == IR_BR_OP; n--) b = b->last->at.succs[0].block;
    return b->last && b->last->op == IR_THROW_OP;
}

/* All errors leave an init of stock by one place, and what cannot be copied has to be in the same state there whichever of
 * them it was. We end it on each way by itself; the rule belongs to the language that programs are written in. */
static bool same_at_every_error(In *in, const InMem *mem) {
    if (mem->is_class || mem->kind != IR_UNINIT_ROOT_SELF || tl_class(in->cx, mem->nodes.items[0].ty, in->f->generics).copyable) return true;
    const uint8_t *first = NULL;
    for (uint32_t i = 0; i < mem->events.count; i++) {
        const InEvent *e = &mem->events.items[i];
        if (e->kind != IN_DESTROY || e->node || !e->before || !ends_in_throw(in, e->inst->block)) continue;
        if (!first) first = e->before;
        if (memcmp(first, e->before, mem->elements)) return in_source(in, mem->mark, "a value that cannot be copied is set on some paths only");
    }
    return true;
}

static bool study(In *in, InMem *mem, const Uses *uses, InSolve *s) {
    const IrValue *x = mem->mark->operands[0];
    mem->kind = (IrUninit)mem->mark->at.number;
    if (!build_tree(in, mem)) return false;
    mem->self_is_object = !x->is_addr;
    if (mem->self_is_object && (mem->kind != IR_UNINIT_ROOT_SELF || !mem->is_class))
        return IN_REFUSE(in, mem->mark, ONE_WHY_BUG, "only a class self without superclass is marked as an object");
    mem->wants_hop = in_wants_hop(in, mem);
    if (!collect(in, mem, uses)) return false;
    if (!s->dom->size[mem->mark->block->id]) return true;       /* stock drops such code before it looks */
    uint8_t *state = ONE_NEW_N(in->arena, uint8_t, mem->elements + 1);
    in_solve(s, mem, state);
    return look_again(in, mem, s, state) && same_at_every_error(in, mem);
}

/* ---- Changing the function ---- */

IrInst *in_put(const InPut *p, IrOp op, IrValue *const *operands, uint32_t count, const IrAttrs *at) {
    if (p->before) return ir_insert_before(p->before, op, operands, count, at, NULL, 0);
    return irb_inst(&p->in->b, op, operands, count, at, NULL, 0);
}

void in_kill(In *in, IrInst *i) { *ONE_PUSH(in->arena, &in->dead) = i; }

static const Ty *flag_type(In *in) { return ty_builtin(in->cx, "Int1"); }

static void set_flag(const InPut *p, IrValue *flag, bool on) {
    IrInst *value = in_put(p, IR_INTEGER_LITERAL_OP, NULL, 0, &(IrAttrs){.ty = flag_type(p->in), .text = sv_from_cstr(on ? "1" : "0")});
    in_put(p, IR_INIT_FLAG_SET_OP, (IrValue *[]){flag, value->results[0]}, 2, NULL);
}

void in_test_flag(In *in, const InMem *mem, uint32_t element, IrBlock *yes, IrBlock *no) {
    IrInst *get = irb_inst(&in->b, IR_INIT_FLAG_GET_OP, &mem->flag[element], 1, NULL, NULL, 0);
    irb_cond_br(&in->b, get->results[0], yes, no);
}

static bool any_set(const InMem *mem, const InNode *n, const uint8_t *state) {
    for (uint32_t e = 0; e < n->count; e++)
        if ((state[e] & IN_SET) && !mem->trivial[n->first + e]) return true;
    return false;
}

static bool nothing_unset(const InMem *mem, const InNode *n, const uint8_t *state) {
    for (uint32_t e = 0; e < n->count; e++)
        if ((state[e] & IN_UNSET) && !mem->trivial[n->first + e]) return false;
    return true;
}

void in_destroy(const InPut *p, const InMem *mem, uint32_t node, IrValue *addr, const uint8_t *state) {
    const InNode *n = &mem->nodes.items[node];
    if (!any_set(mem, n, state) || (node && in_trivial(p->in, n->ty))) return;
    if (nothing_unset(mem, n, state)) { in_put1(p, IR_DESTROY_ADDR_OP, addr, NULL); return; }
    if (!n->child_count) {
        IrBlock *yes = irb_block(&p->in->b), *on = irb_block(&p->in->b);
        in_test_flag(p->in, mem, n->first, yes, on);
        irb_at(&p->in->b, yes);
        in_put1(p, IR_DESTROY_ADDR_OP, addr, NULL);
        irb_br(&p->in->b, on, NULL, 0);
        irb_at(&p->in->b, on);
        return;
    }
    for (uint32_t i = 0; i < n->child_count; i++) {
        const InNode *c = &mem->nodes.items[n->child + i];
        const uint8_t *part = state + (c->first - n->first);
        if (!any_set(mem, c, part)) continue;
        IrAttrs at = {.decl = n->is_tuple ? NULL : c->field, .index = n->is_tuple ? i : 0};
        IrValue *a = in_put1(p, n->is_tuple ? IR_TUPLE_ELEMENT_ADDR_OP : IR_STRUCT_ELEMENT_ADDR_OP, addr, &at);
        in_destroy(p, mem, n->child + i, a, part);
    }
}

/* Moves `at` and what follows into a block of its own; the builder stands where they were. Callers go from the end of a
 * block to its start, so that nothing is moved twice. */
static IrBlock *split_before(In *in, IrInst *at) {
    IrBlock *old = at->block, *tail = irb_block(&in->b);
    irb_at(&in->b, tail);
    tail->first = at;
    tail->last = old->last;
    old->last = at->prev;
    if (at->prev) at->prev->next = NULL;
    else old->first = NULL;
    at->prev = NULL;
    for (IrInst *i = at; i; i = i->next) {
        i->block = tail;
        for (uint32_t r = 0; r < i->result_count; r++)
            if (i->results[r]->block == old) i->results[r]->block = tail;
    }
    irb_at(&in->b, old);
    in->b.loc = at->loc;
    return tail;
}

/* ---- One event at a time ---- */

static uint32_t stored_flags(In *in, const IrInst *i, Found f) {
    if (in_trivial(in, i->operands[0]->ty)) return IR_F_TRIVIAL;
    return f == FOUND_ALL ? IR_F_ASSIGN : IR_F_INIT;
}

/* The same operands with another meaning, so the instruction can stay where it is. */
static void rewrite_store(In *in, IrInst *i, Found f) {
    uint32_t other = i->at.flags & ~(uint32_t)(IR_F_INIT | IR_F_ASSIGN | IR_F_TRIVIAL);
    switch (i->op) {
    case IR_ASSIGN_OP: i->op = IR_STORE_OP; i->at.flags = other | stored_flags(in, i, f); return;
    case IR_STORE_OP: i->at.flags = other | stored_flags(in, i, f); return;
    case IR_STORE_REF_OP: i->at.flags = other | (f == FOUND_ALL ? IR_F_ASSIGN : IR_F_INIT); return;
    case IR_COPY_ADDR_OP: i->at.flags = other | (f == FOUND_ALL ? 0 : IR_F_INIT); return;
    default: return;
    }
}

static void to_dealloc_box(IrInst *i, const Ty *content) {
    uint32_t implicit = i->at.flags & IR_F_IMPLICIT;
    i->op = IR_DEALLOC_BOX_OP;
    i->at = (IrAttrs){.ty = content, .flags = implicit};
}

static void later(In *in, InMem *mem, InEvent *e) { *ONE_PUSH(in->arena, &in->dynamic) = (InDynamic){e->order, mem, e}; }

static IrValue *box_content(const InPut *p, const InMem *mem, IrValue *box) {
    return in_put1(p, IR_PROJECT_BOX_OP, box, &(IrAttrs){.ty = mem->nodes.items[0].ty});
}

/* Nobody else can reach what is not set yet, so the access around its first store needs no check at run time. */
static void quiet_access(IrInst *store) {
    IrInst *access = store->op == IR_ASSIGN_OP ? store->operands[1]->def : NULL;
    if (!access || access->op != IR_BEGIN_ACCESS_OP || access->at.number != IR_ACCESS_MODIFY) return;
    access->at.number = IR_ACCESS_INIT;
    access->at.flags &= ~(uint32_t)IR_F_DYNAMIC;
}

static void change_assign(In *in, InMem *mem, InEvent *e) {
    const InNode *n = &mem->nodes.items[e->node];
    Found f = found(mem, n, e->before);
    if (f == FOUND_SOME) {
        if (needs_flags(mem, n, e->before)) later(in, mem, e);
        else in_destroy(&(InPut){in, e->inst}, mem, e->node, e->value, e->before);
    }
    if (f == FOUND_NOTHING) quiet_access(e->inst);
    rewrite_store(in, e->inst, f);
}

static void change_destroy(In *in, InMem *mem, InEvent *e) {
    const InNode *n = &mem->nodes.items[e->node];
    InPut here = {in, e->inst};
    if (nothing_unset(mem, n, e->before) && (any_set(mem, n, e->before) || e->kind == IN_DESTROY_BOX)) return;
    if (needs_flags(mem, n, e->before)) { later(in, mem, e); return; }
    if (any_set(mem, n, e->before))
        in_destroy(&here, mem, e->node, e->kind == IN_DESTROY_BOX ? box_content(&here, mem, e->value) : e->value, e->before);
    if (e->kind == IN_DESTROY_BOX) to_dealloc_box(e->inst, n->ty);
    else in_kill(in, e->inst);
}

static void change_destroy_self(In *in, InMem *mem, InEvent *e) {
    if (!in_self_is_static(mem, e)) { later(in, mem, e); return; }
    if (all_are(e->before, 0, mem->elements, IN_SET)) return;
    in_destroy_self(&(InPut){in, e->inst}, mem, e);
    in_kill(in, e->inst);
}

static void change_given_self(In *in, InMem *mem, InEvent *e) {
    if (in_self_is_static(mem, e)) in_destroy_self(&(InPut){in, e->inst}, mem, e);
    else later(in, mem, e);
}

/* The start of a block that only this edge leads to. */
static IrInst *edge_start(In *in, IrInst *t, uint32_t s) {
    IrBlock *to = t->at.succs[s].block;
    if (to->preds.count == 1) return to->first;
    IrBlock *between = irb_block(&in->b);
    IrValue **args = ONE_NEW_N(in->arena, IrValue *, to->params.count + 1);
    for (uint32_t p = 0; p < to->params.count; p++) {
        const IrValue *x = to->params.items[p];
        args[p] = irb_param(&in->b, between, x->ty, x->is_addr, x->own);
    }
    in->b.loc = t->loc;
    irb_at(&in->b, between);
    irb_br(&in->b, to, args, to->params.count);
    t->at.succs[s].block = between;
    *ONE_PUSH(in->cx->arena, &between->preds) = t->block;
    return between->first;
}

/* Behind the instruction, but not inside an access or a borrow that it stands in. */
static IrInst *after_scope(IrInst *i) {
    for (i = i->next; i->op == IR_END_ACCESS_OP || i->op == IR_END_BORROW_OP; i = i->next) {}
    return i;
}

/* Whether what the init accessor sets is set already is only known when the program runs. */
bool in_sets_again_by_flags(const InMem *mem, const InEvent *e) {
    for (uint32_t i = 0; i < e->storage->initializes.count; i++) {
        const uint32_t node = id_map_get(&mem->fields, e->storage->initializes.items[i]);
        const InNode *n = node == ID_MAP_NONE ? NULL : &mem->nodes.items[node];
        if (n && found(mem, n, e->before + n->first) == FOUND_SOME && needs_flags(mem, n, e->before + n->first)) return true;
    }
    return false;
}

/* Which elements the event changes, and to what; false: none. */
static bool new_flags(const InMem *mem, const InEvent *e, uint32_t *first, uint32_t *count, bool *on) {
    const InNode *n = &mem->nodes.items[e->node];
    *first = n->first;
    *count = n->count;
    *on = false;
    switch (e->kind) {
    case IN_READ: case IN_LENT: case IN_WHOLE: case IN_ISOLATION: case IN_SELF_CALL: case IN_GONE: return false;
    case IN_START: case IN_DESTROY_SELF: *first = 0; *count = mem->elements; return true;
    case IN_TAKE: case IN_TAKE_SELF: case IN_DESTROY: case IN_DESTROY_BOX: return true;
    case IN_INIT: case IN_ASSIGN: *on = true; return true;
    case IN_FIRST_SELF: case IN_GIVEN_SELF: case IN_ACCESSOR: *first = 0; *count = mem->elements; *on = true; return true;
    }
    return false;
}

/* The state after the event says it for the events that change several elements in different ways. */
static void update_flags(In *in, const InMem *mem, const InEvent *e, IrInst *place, uint8_t *scratch) {
    uint32_t first, count;
    bool on;
    if (!new_flags(mem, e, &first, &count, &on)) return;
    bool mixed = e->kind == IN_START || e->kind == IN_FIRST_SELF || e->kind == IN_GIVEN_SELF || e->kind == IN_ACCESSOR;
    if (mixed) { memset(scratch, 0, mem->elements); in_effect(mem, e, scratch); }
    for (uint32_t k = first; k < first + count; k++)
        if (mem->flag[k] && (!mixed || scratch[k])) set_flag(&(InPut){in, place}, mem->flag[k], mixed ? scratch[k] == IN_SET : on);
}

static bool change_event(In *in, InMem *mem, InEvent *e) {
    switch (e->kind) {
    case IN_ASSIGN: if (e->before) change_assign(in, mem, e); return true;
    case IN_DESTROY: case IN_DESTROY_BOX: if (e->before) change_destroy(in, mem, e); return true;
    case IN_DESTROY_SELF: if (e->before) change_destroy_self(in, mem, e); return true;
    case IN_ISOLATION: return !e->before || in_isolation(in, mem, e);
    case IN_ACCESSOR:
        if (!e->before) return true;
        if (!in_sets_again_by_flags(mem, e)) return in_accessor(in, mem, e);
        later(in, mem, e);
        return true;
    case IN_GIVEN_SELF: if (e->before) change_given_self(in, mem, e);  /* fall through */
    case IN_FIRST_SELF: rewrite_store(in, e->inst, FOUND_NOTHING); return true;
    default: return true;
    }
}

static bool change_mem(In *in, InMem *mem) {
    bool flags = false;
    for (uint32_t k = 0; k < mem->elements; k++) flags |= mem->flag[k] != NULL;
    uint8_t *scratch = ONE_NEW_N(in->arena, uint8_t, mem->elements + 1);
    for (uint32_t n = 0; n < mem->events.count; n++) {
        InEvent *e = &mem->events.items[n];
        if (!change_event(in, mem, e)) return false;
        if (!flags && !e->completes) continue;
        IrInst *place = e->on_edge ? edge_start(in, e->inst, 0) : e->inst->next ? e->inst->next : e->inst;
        if (flags) update_flags(in, mem, e, place, scratch);
        if (e->completes) in_hop(&(InPut){in, e->on_edge ? place : after_scope(e->inst)}, mem);
    }
    return true;
}

static int last_first(const void *a, const void *b) {
    const InDynamic *x = a, *y = b;
    return x->order == y->order ? 0 : x->order > y->order ? -1 : 1;
}

static bool change_dynamic(In *in, const InDynamic *d) {
    const InEvent *e = d->event;
    IrBlock *tail = split_before(in, e->inst);
    InPut end = {in, NULL};
    switch (e->kind) {
    case IN_DESTROY_SELF: in_destroy_self(&end, d->mem, e); in_kill(in, e->inst); break;
    case IN_GIVEN_SELF: in_destroy_self(&end, d->mem, e); break;
    case IN_DESTROY_BOX:
        in_destroy(&end, d->mem, e->node, box_content(&end, d->mem, e->value), e->before);
        to_dealloc_box(e->inst, d->mem->nodes.items[0].ty);
        break;
    case IN_DESTROY: in_destroy(&end, d->mem, e->node, e->value, e->before); in_kill(in, e->inst); break;
    case IN_ACCESSOR: in_empty_fields(&end, d->mem, e); break;
    default: in_destroy(&end, d->mem, e->node, e->value, e->before); break;
    }
    irb_br(&in->b, tail, NULL, 0);
    return e->kind != IN_ACCESSOR || in_accessor(in, d->mem, e);
}

/* ---- The whole function ---- */

static void add_flags(In *in, InMem *mem, IrInst *first) {
    InPut start = {in, first};
    for (uint32_t e = 0; e < mem->elements; e++) {
        if (!mem->flagged[e]) continue;
        mem->flag[e] = in_put(&start, IR_ALLOC_STACK_OP, NULL, 0, &(IrAttrs){.ty = flag_type(in)})->results[0];
        *ONE_PUSH(in->arena, &in->flags) = mem->flag[e];
    }
}

/* The flags lie below everything else on the stack, so they go last. */
static void drop_flags(In *in, IrInst *end) {
    if (end->op != IR_RETURN_OP && end->op != IR_THROW_OP && end->op != IR_UNWIND_OP) return;
    for (uint32_t n = in->flags.count; n-- > 0;) in_put1(&(InPut){in, end}, IR_DEALLOC_STACK_OP, in->flags.items[n], NULL);
}

/* Memory that nobody marked is always set, and so is what no path leads to. */
static bool plain_raw(In *in) {
    for (uint32_t b = 0; b < in->f->blocks.count; b++) {
        IrBlock *block = in->f->blocks.items[b];
        for (IrInst *i = block->first; i; i = i->next) {
            if (i->op == IR_ASSIGN_OP) rewrite_store(in, i, FOUND_ALL);
            if (i->op == IR_ASSIGN_OR_INIT_OP && !in_call_setter(in, i)) return false;
        }
        drop_flags(in, block->last);
    }
    return true;
}

static void remove_marks(In *in, const Uses *uses) {
    IrValue **by = ONE_NEW_N(in->arena, IrValue *, in->f->value_count + 1);
    for (uint32_t m = 0; m < uses->marks.count; m++) by[uses->marks.items[m]->results[0]->id] = uses->marks.items[m]->operands[0];
    for (uint32_t m = 0; m < uses->moves.count; m++) by[uses->moves.items[m]->results[0]->id] = uses->moves.items[m]->operands[0];
    ir_replace_uses(in->f, by);
    for (uint32_t m = 0; m < uses->marks.count; m++) ir_remove(uses->marks.items[m]);
    for (uint32_t m = 0; m < uses->moves.count; m++) ir_remove(uses->moves.items[m]);
}

/* An object that cannot be copied is consumed at most once in any valid IR, so its mark has nothing left to ask. What
 * is moved out of memory is followed first; nothing is left to decide about it afterwards. */
static bool check_moves(In *in, Uses *uses) {
    bool in_memory = false;
    for (uint32_t m = 0; m < uses->moves.count; m++) in_memory |= uses->moves.items[m]->operands[0]->is_addr;
    if (!in_memory) return true;
    if (!ir_move_pass(in->m, in->f)) return false;
    *uses = find_uses(in);
    return true;
}

static const Ty *copied_type(const IrInst *i) {
    if (i->op == IR_COPY_VALUE_OP || (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY)) || (i->op == IR_COPY_ADDR_OP && !(i->at.flags & IR_F_TAKE)))
        return i->operands[0]->ty;
    return NULL;
}

/* Raw IR may copy what cannot be copied: such a copy stands for a borrow or a move, and which one is not worked out here. */
static bool check_copies(In *in) {
    IrMap seen = {.arena = in->arena};
    for (uint32_t b = 0; b < in->f->blocks.count; b++)
        for (const IrInst *i = in->f->blocks.items[b]->first; i; i = i->next) {
            const Ty *t = copied_type(i);
            if (!t || id_map_get(&seen, t) != ID_MAP_NONE) continue;
            TlClass is = tl_class(in->cx, t, in->f->generics);
            if (is.known && !is.copyable) return IN_REFUSE(in, i, ONE_WHY_UNSUPPORTED, "a copy of a noncopyable value");
            id_map_put(&seen, t, 0);
        }
    return true;
}

static bool study_all(In *in, InMem *mems, const Uses *uses) {
    uint32_t mark = one_mark(in->cx);
    InSolve s;
    in_solver(&s, in);
    for (uint32_t n = 0; n < uses->marks.count; n++) {
        mems[n].mark = uses->marks.items[n];
        study(in, &mems[n], uses, &s);
    }
    return one_clean_since(in->cx, mark);
}

static bool run(In *in) {
    if (!open_boxes(in)) return false;
    if (!check_copies(in)) return false;
    Uses uses = find_uses(in);
    if (!uses.has_raw) return true;
    if (!check_moves(in, &uses)) return false;
    InMem *mems = ONE_NEW_N(in->arena, InMem, uses.marks.count + 1);
    if (!study_all(in, mems, &uses)) return false;
    IrInst *first = in->f->blocks.items[0]->first;
    for (uint32_t n = 0; n < uses.marks.count; n++) add_flags(in, &mems[n], first);
    for (uint32_t n = 0; n < uses.marks.count; n++)
        if (!change_mem(in, &mems[n])) return false;
    if (in->dynamic.count) qsort(in->dynamic.items, in->dynamic.count, sizeof *in->dynamic.items, last_first);
    for (uint32_t n = 0; n < in->dynamic.count; n++) if (!change_dynamic(in, &in->dynamic.items[n])) return false;
    if (in->asked.count) {
        IrValue **by = ONE_NEW_N(in->arena, IrValue *, in->f->value_count + 1);
        for (uint32_t n = 0; n < in->asked.count; n++) by[in->asked.items[n]->id] = in->answers.items[n];
        ir_replace_uses(in->f, by);
    }
    for (uint32_t n = 0; n < in->dead.count; n++) ir_remove(in->dead.items[n]);
    in->dead.count = 0;
    if (!plain_raw(in)) return false;
    for (uint32_t n = 0; n < in->dead.count; n++) ir_remove(in->dead.items[n]);
    if (uses.marks.count || uses.moves.count) remove_marks(in, &uses);
    close_boxes(in);
    ir_preds(in->f);
    return true;
}

bool ir_init_pass(IrModule *m, IrFunc *f) {
    if (f->is_declaration || f->stage == IR_CANONICAL) return true;
    Arena arena;
    const char *outer = m->cx->symbol;
    arena_init(&arena, 64u * 1024u);
    m->cx->symbol = f->symbol;
    In in = {.cx = m->cx, .m = m, .f = f, .arena = &arena, .b = {.m = m, .f = f, .loc = f->loc, .implicit = true}};
    bool ok = run(&in);
    if (ok) {
        ir_nest(f);
        f->stage = IR_CANONICAL;
    }
    m->cx->symbol = outer;
    arena_free(&arena);
    return ok;
}
