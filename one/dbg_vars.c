/*
 * dbg_vars.c: which variable can be seen from where, and where it is.
 *
 * Every value has a home of its own for as long as the function runs, so a variable has one place and needs no list of
 * them. Its scope is a block of the function: all code that lowering wrote after the variable was bound and before its
 * scope ended (IrScope). A block can lie in several parts. Parameters and captures belong to the function itself.
 */
#include "dbg.h"

#include <string.h>

enum { OP_DEREF = 0x06, OP_AND = 0x1a, OP_PLUS_UCONST = 0x23, OP_BREG0 = 0x70, OP_REG0 = 0x50, OP_FBREG = 0x91, OP_ENTRY_VALUE = 0xa3 };
enum { CONTEXT_REG = 22, FRAME_REG = 29, CONTEXT_SLOT = -8 };       /* x29 - 8: the async context, see compiler/async_frame.c */
/* Of a metadata record or object header: where the arguments of a struct or enum begin. */
enum { VALUE_ARGUMENTS = 16 };

typedef enum PlaceKind { NOWHERE = 0, NO_BITS, IN_FRAME, IN_CONTEXT, IN_BUFFER } PlaceKind;
typedef struct Place {
    PlaceKind kind;
    bool deref;                      /* the address of the variable is there */
    int64_t offset;                  /* from x29, from the start of the async context, or in the coroutine's buffer */
} Place;

/* A generic parameter: read the word at `place`, then follow each step: add it and read the word there. The last word is
 * not read: it is the variable. */
typedef struct Parameter {
    uint32_t depth, index;
    bool is_length;                  /* the number of elements of pack `index` */
    Place place;
    uint32_t steps[2]; uint32_t step_count;
} Parameter;

typedef struct Mark { uint32_t pc; const IrScope *scope; } Mark;

typedef struct Body {
    const IrFunc *ir;
    uint32_t mark;                   /* its first one */
    bool done;                       /* the places are known */
    Place *places;                   /* by IrScope.id */
    Parameter *parameters; uint32_t parameter_count;
} Body;

/* A lexical block of the piece that is being described. */
typedef struct Block {
    uint32_t piece;                  /* 0: of none */
    DebugEntry *entry;
    ONE_VEC(DebugRange) ranges;
} Block;

struct Dbg {
    DebugEntry *unit, *module;
    DbgTypes *types;
    ONE_VEC(Mark) marks;
    ONE_VEC(Body) bodies;
    ONE_VEC(const IrGlobal *) globals;
    /* How far dbg_function has come. */
    uint32_t body, mark, piece;
    const IrScope *scope;
    Block *blocks;                   /* by IrScope.id, of bodies.items[body - 1] */
    const IrFunc *described;
};

bool dbg_begin(EmModule *em) {
    OneCx *cx = em->cx;
    struct Dbg *d = em->dbg = ONE_NEW(cx->arena, struct Dbg);
    d->unit = dbg_entry(cx, NULL, DBG_compile_unit, &(DbgAttrs){0});
    d->types = dbg_types_new(cx, d->unit);
    d->module = dbg_module(d->types, cx->options->module_name);
    return true;
}

/* ---- While the code is written ---- */

void dbg_at(EmFn *e, const IrScope *scope) {
    struct Dbg *d = e->em->dbg;
    Arena *arena = e->cx->arena;
    Body *b = d->bodies.count ? &d->bodies.items[d->bodies.count - 1] : NULL;
    if (!b || b->done || b->ir != e->f) {
        b = ONE_PUSH(arena, &d->bodies);
        *b = (Body){.ir = e->f, .mark = d->marks.count};
    }
    const uint32_t pc = em_pc(e);
    if (d->marks.count > b->mark) {
        Mark *last = &d->marks.items[d->marks.count - 1];
        if (last->scope == scope) return;
        if (last->pc == pc) { last->scope = scope; return; }
    }
    *ONE_PUSH(arena, &d->marks) = (Mark){pc, scope};
}

static Place place_at(const EmFn *e, uint32_t offset, bool deref) {
    const EmMem m = em_slot((EmFn *)e, offset);
    switch (e->frame) {
    case EM_ASYNC: return (Place){IN_CONTEXT, deref, m.offset};
    case EM_CORO: if (m.base != FRAME_REG) return (Place){IN_BUFFER, deref, m.offset}; break;
    case EM_SYNC:
        /* DW_AT_frame_base is x29, so sync locations stay x29-relative even for SP-based slots. */
        return (Place){IN_FRAME, deref, -(int64_t)e->plan->save_bytes - (int64_t)offset};
    }
    return (Place){IN_FRAME, deref, m.offset};
}

static Place place_of(const EmFn *e, const IrValue *v) {
    const EmHome *h = &e->homes[v->id];
    if (h->kind == EM_HOME_NONE) return (Place){!v->is_addr && (v->def ? v->def->block : v->block) ? NO_BITS : NOWHERE, false, 0};
    return place_at(e, h->offset, v->is_addr && h->kind == EM_HOME_SLOT);
}

/* False: the metadata is found only by code that the debugger cannot follow. */
static bool parameter_place(const EmFn *e, const AbiGeneric *key, Parameter *out) {
    if (!e->plan || !e->plan->arguments || key->arg >= e->abi->arg_count || key->step_count > 1) return false;
    const AbiArg *arg = &e->abi->args[key->arg];
    const uint32_t saved = e->plan->arguments[key->arg];
    bool is_class = false;
    if (saved) {
        out->place = place_at(e, saved, false);
        is_class = key->of_instance;
    } else {
        const IrBlock *entry = e->f->blocks.items[0];
        if (arg->ir_index >= entry->params.count) return false;
        out->place = place_of(e, entry->params.items[arg->ir_index]);
        out->place.deref = false;
        if (out->place.kind == NOWHERE || out->place.kind == NO_BITS) return false;
    }
    if (!key->step_count) return !key->of_instance;
    const AbiStep *s = key->steps;
    if (s->kind == ABI_STEP_CONTEXT) {
        const AbiBox *box = e->f->context;
        if (!box) return false;
        out->steps[out->step_count++] = box->header + s->index * 8;
        return true;
    }
    if (s->kind != ABI_STEP_TYPE_ARG || !s->owner) return false;
    if (s->owner->kind == DCL_STRUCT || s->owner->kind == DCL_ENUM) {
        out->steps[out->step_count++] = VALUE_ARGUMENTS + s->index * 8;
        return true;
    }
    const RtDecl *owner = sym_rt_decl(e->cx, s->owner);
    const RtClassMembers *layout = owner && e->em->rt && owner->kind == RT_DECL_CLASS ? rt_class_arguments(e->em->rt, owner) : NULL;
    if (!layout || !layout->fixed) return false;
    if (key->of_instance && !is_class) {
        if (!rt_counted_by_swift(owner)) return false;       /* the word has more in it than the class */
        out->steps[out->step_count++] = 0;
    }
    out->steps[out->step_count++] = layout->generic_args + 8 * s->index;
    return true;
}

static void parameters(EmFn *e, Body *b) {
    const uint32_t n = e->abi->generic_count;
    b->parameters = ONE_NEW_N(e->cx->arena, Parameter, n + 1);
    uint32_t packs = 0;
    for (uint32_t i = 0; i < n; i++) {
        const AbiGeneric *key = &e->abi->generics[i];
        const bool is_length = key->kind == ABI_ARG_PACK_LENGTH;
        if (!is_length && ((key->kind != ABI_ARG_METADATA && key->kind != ABI_ARG_METADATA_PACK) || !ty_is(key->type, TY_PARAM))) continue;
        Parameter p = {.is_length = is_length, .index = is_length ? packs++ : key->type->as.param.index,
                       .depth = is_length ? 0 : key->type->as.param.depth};
        if (parameter_place(e, key, &p)) b->parameters[b->parameter_count++] = p;
    }
}

void dbg_body(EmFn *e) {
    struct Dbg *d = e->em->dbg;
    Body *b = d->bodies.count ? &d->bodies.items[d->bodies.count - 1] : NULL;
    if (!b || b->ir != e->f || b->done) return;
    b->done = true;
    b->places = ONE_NEW_N(e->cx->arena, Place, e->f->scopes.count + 1);
    for (uint32_t i = 0; i < e->f->scopes.count; i++) b->places[i] = place_of(e, e->f->scopes.items[i]->value);
    parameters(e, b);
}

void dbg_global(EmModule *em, const IrGlobal *g) { *ONE_PUSH(em->cx->arena, &em->dbg->globals) = g; }

/* ---- Locations ---- */

typedef struct Expr { uint8_t bytes[48]; uint32_t count; } Expr;

static void op(Expr *x, uint8_t byte) { x->bytes[x->count++] = byte; }
static void unsigned_number(Expr *x, uint64_t v) {
    do { op(x, (uint8_t)((v & 127) | (v > 127 ? 128 : 0))); v >>= 7; } while (v);
}
static void signed_number(Expr *x, int64_t v) {
    for (;;) {
        const uint8_t byte = (uint8_t)((uint64_t)v & 127);
        v = v < 0 ? ~(~v >> 7) : v >> 7;
        if ((v == 0 && !(byte & 64)) || (v == -1 && (byte & 64))) { op(x, byte); return; }
        op(x, byte | 128);
    }
}
static void plus(Expr *x, uint64_t n) {
    if (!n) return;
    op(x, OP_PLUS_UCONST);
    unsigned_number(x, n);
}

/* An async piece that somebody resumed finds the context in the register that it was entered with: its own, or that of
 * the function that it had called, whose first word is ours. This holds as well while the task is suspended, when there
 * is no frame. The first piece makes the context itself and has it in its frame only. */
typedef enum Entry { AT_START, RESUMED, RESUMED_BY_CALLEE } Entry;

static Entry entry_of(const EmRange *range) {
    if (!range->resume) return AT_START;
    const char *end = range->symbol + strlen(range->symbol);
    while (end > range->symbol && (end[-1] == '_' || (end[-1] >= '0' && end[-1] <= '9'))) end--;
    return end - range->symbol >= 2 && end[-2] == 'T' && end[-1] == 'Q' ? RESUMED_BY_CALLEE : RESUMED;
}

static void expression(Expr *x, const Place *p, Entry entry) {
    switch (p->kind) {
    case NOWHERE: case NO_BITS: return;
    case IN_FRAME: op(x, OP_FBREG); signed_number(x, p->offset); break;
    case IN_BUFFER: op(x, OP_BREG0 + 28); signed_number(x, p->offset); break;
    case IN_CONTEXT:
        if (entry == AT_START) {
            op(x, OP_FBREG);
            signed_number(x, CONTEXT_SLOT);
            op(x, OP_DEREF);
        } else {
            op(x, OP_ENTRY_VALUE);
            op(x, 1);
            op(x, OP_REG0 + CONTEXT_REG);
            if (entry == RESUMED_BY_CALLEE) op(x, OP_DEREF);
        }
        plus(x, (uint64_t)p->offset);
        break;
    }
    if (p->deref) op(x, OP_DEREF);
}

static void location(OneCx *cx, DbgAttrs *a, const Expr *x) {
    if (!x->count) return;
    uint8_t *bytes = ONE_NEW_N(cx->arena, uint8_t, x->count);
    memcpy(bytes, x->bytes, x->count);
    DebugAttribute *at = dbg_attr(a, DBG_AT_location, DEBUG_FORM_EXPRESSION);
    at->length = x->count;
    at->as.bytes = bytes;
}

/* ---- Entries of a function ---- */

typedef struct Out {
    OneCx *cx;
    struct Dbg *d;
    const Body *body;
    const DebugFunction *f;
    DebugEntry *function;
    Entry entry;
} Out;

static bool is_inout(const IrFunc *f, const IrValue *v) {
    const uint32_t first = ir_sig_first_param(f->sig);
    if (v->def || v->index < first || v->index - first >= f->sig->param_count) return false;
    const IrConv conv = f->sig->params[v->index - first].conv;
    return conv == IR_INDIRECT_INOUT || conv == IR_PACK_INOUT;
}

static void variable(Out *o, DebugEntry *parent, const IrScope *s) {
    OneCx *cx = o->cx;
    const Dcl *var = s->var;
    const bool constant = var->kind == DCL_PARAM ? !is_inout(o->body->ir, s->value) : (var->flags & DCL_F_LET) != 0;
    DbgAttrs a = {0};
    Expr x = {0};
    expression(&x, &o->body->places[s->id], o->entry);
    location(cx, &a, &x);
    if (o->body->places[s->id].kind == NO_BITS) dbg_number(&a, DBG_AT_const_value, 0);
    dbg_string(&a, DBG_AT_name, arena_copy_bytes(cx->arena, var->name.ptr, var->name.len));
    if (var->loc.line) {
        dbg_number(&a, DBG_AT_decl_file, o->f->file);
        dbg_number(&a, DBG_AT_decl_line, var->loc.line);
    }
    const DebugEntry *type = dbg_type(o->d->types, s->value->ty, o->body->ir->generics, constant);
    if (type) dbg_ref(&a, DBG_AT_type, type);
    const bool is_param = s->is_param && !s->is_made_here;
    if (is_param && var->kind == DCL_PARAM && var->sub == UINT32_MAX) dbg_flag(&a, DBG_AT_artificial);
    dbg_entry(cx, parent, is_param ? DBG_formal_parameter : DBG_variable, &a);
}

static const IrScope *block_of(const IrScope *s) {
    while (s && s->is_param) s = s->parent;
    return s;
}

static Block *open_block(Out *o, const IrScope *s) {
    Block *b = &o->d->blocks[s->id];
    if (b->piece == o->d->piece) return b;
    *b = (Block){.piece = o->d->piece, .entry = dbg_entry(o->cx, NULL, DBG_lexical_block, &(DbgAttrs){0})};
    variable(o, b->entry, s);
    return b;
}

static void add_code(Out *o, const IrScope *s, uint32_t start, uint32_t end) {
    Block *b = open_block(o, s);
    if (start >= end) return;
    if (b->ranges.count && b->ranges.items[b->ranges.count - 1].end == start) {
        b->ranges.items[b->ranges.count - 1].end = end;
        return;
    }
    if (!b->ranges.count) {
        const IrScope *around = block_of(s->parent);
        debug_entry_add(around ? open_block(o, around)->entry : o->function, b->entry);
    }
    *ONE_PUSH(o->cx->arena, &b->ranges) = (DebugRange){start, end};
}

/* The blocks that are open form a path to the outermost one. Only those that end or begin are touched. */
typedef struct Open { const IrScope *scope; uint32_t start; } Open;
typedef struct Path { ONE_VEC(Open) open; ONE_VEC(const IrScope *) next; } Path;

static void go_to(Out *o, Path *path, const IrScope *to, uint32_t pc) {
    path->next.count = 0;
    for (to = block_of(to); to; to = block_of(to->parent)) {
        while (path->open.count && path->open.items[path->open.count - 1].scope->id > to->id) {
            const Open *last = &path->open.items[--path->open.count];
            add_code(o, last->scope, last->start, pc);
        }
        if (path->open.count && path->open.items[path->open.count - 1].scope == to) break;
        *ONE_PUSH(o->cx->scratch, &path->next) = to;
    }
    while (!to && path->open.count) {
        const Open *last = &path->open.items[--path->open.count];
        add_code(o, last->scope, last->start, pc);
    }
    for (uint32_t i = path->next.count; i > 0; i--) *ONE_PUSH(o->cx->scratch, &path->open) = (Open){path->next.items[i - 1], pc};
}

static void close_blocks(OneCx *cx, struct Dbg *d, const Body *b) {
    for (uint32_t i = 0; i < b->ir->scopes.count; i++) {
        Block *block = &d->blocks[i];
        if (block->piece != d->piece || !block->ranges.count) continue;
        DbgAttrs a = {0};
        if (block->ranges.count == 1) {
            dbg_attr(&a, DBG_AT_low_pc, DEBUG_FORM_ADDRESS)->as.number = block->ranges.items[0].start;
            dbg_number(&a, DBG_AT_high_pc, block->ranges.items[0].end - block->ranges.items[0].start);
        } else {
            DebugAttribute *at = dbg_attr(&a, DBG_AT_ranges, DEBUG_FORM_RANGES);
            at->length = block->ranges.count;
            at->as.ranges = block->ranges.items;
        }
        DebugAttribute *kept = ONE_NEW_N(cx->arena, DebugAttribute, a.count);
        memcpy(kept, a.items, a.count * sizeof *kept);
        block->entry->attributes = kept;
        block->entry->attribute_count = a.count;
    }
}

static void metadata(Out *o, const Parameter *p) {
    OneCx *cx = o->cx;
    DbgAttrs a = {0};
    Expr x = {0};
    expression(&x, &p->place, o->entry);
    for (uint32_t i = 0; i < p->step_count; i++) {
        op(&x, OP_DEREF);
        plus(&x, p->steps[i]);
    }
    location(cx, &a, &x);
    const DebugEntry *type;
    if (p->is_length) {
        dbg_string(&a, DBG_AT_name, one_printf(cx->arena, "$pack_count_%u", p->index));
        type = dbg_type(o->d->types, ty_builtin(cx, "Int64"), NULL, true);
    } else {
        dbg_string(&a, DBG_AT_name, one_printf(cx->arena, "$\317\204_%u_%u", p->depth, p->index));
        const StrView name = o->body->ir->decl ? dcl_generic_name(cx, o->body->ir->decl, p->depth, p->index) : sv_empty();
        type = dbg_metadata_type(o->d->types, name.len ? arena_copy_bytes(cx->arena, name.ptr, name.len) :
                                 one_printf(cx->arena, "\317\204_%u_%u", p->depth, p->index));
    }
    if (type) dbg_ref(&a, DBG_AT_type, type);
    dbg_flag(&a, DBG_AT_artificial);
    dbg_entry(cx, o->function, DBG_variable, &a);
}

static const uint8_t frame_base[] = {OP_REG0 + FRAME_REG};

static DebugEntry *subprogram(OneCx *cx, struct Dbg *d, const IrFunc *ir, const DebugFunction *f) {
    DbgAttrs a = {0};
    dbg_attr(&a, DBG_AT_low_pc, DEBUG_FORM_ADDRESS)->as.number = f->offset;
    dbg_number(&a, DBG_AT_high_pc, f->size);
    DebugAttribute *base = dbg_attr(&a, DBG_AT_frame_base, DEBUG_FORM_EXPRESSION);
    base->length = sizeof frame_base;
    base->as.bytes = frame_base;
    dbg_string(&a, DBG_AT_linkage_name, f->linkage_name);
    if (f->name) dbg_string(&a, DBG_AT_name, f->name);
    if (f->line) {
        dbg_number(&a, DBG_AT_decl_file, f->file);
        dbg_number(&a, DBG_AT_decl_line, f->line);
    }
    const IrSig *sig = ir ? ir->sig : NULL;
    const Ty *result = !sig ? NULL : !sig->result_count ? ty_void(cx) : sig->result_count == 1 ? sig->results[0].ty : NULL;
    const DebugEntry *type = result ? dbg_type(d->types, result, ir->generics, false) : NULL;
    if (type) dbg_ref(&a, DBG_AT_type, type);
    if (f->artificial) dbg_flag(&a, DBG_AT_artificial);
    if (f->external) dbg_flag(&a, DBG_AT_external);
    return dbg_entry(cx, d->module, DBG_subprogram, &a);
}

void dbg_function(EmModule *em, const EmRange *range, const IrFunc *ir, const DebugFunction *f) {
    OneCx *cx = em->cx;
    struct Dbg *d = em->dbg;
    Out o = {.cx = cx, .d = d, .f = f, .entry = entry_of(range), .function = subprogram(cx, d, ir, f)};
    if (!ir) return;
    if (d->described != ir) {
        while (d->body < d->bodies.count && d->bodies.items[d->body].ir != ir) d->body++;
        if (d->body == d->bodies.count) return;
        d->described = ir;
        d->mark = d->bodies.items[d->body].mark;
        d->scope = NULL;
        d->blocks = ONE_NEW_N(cx->arena, Block, ir->scopes.count + 1);
        d->piece = 0;
        d->body++;
    }
    const Body *b = o.body = &d->bodies.items[d->body - 1];
    d->piece++;
    if (!b->done) return;
    for (uint32_t i = 0; i < b->parameter_count; i++) metadata(&o, &b->parameters[i]);
    if (ir->file == ONE_NO_FILE) return;                     /* the text of a library body is not here, as in stock */
    for (uint32_t i = 0; i < ir->scopes.count; i++) if (ir->scopes.items[i]->is_param) variable(&o, o.function, ir->scopes.items[i]);
    Path path = {0};
    go_to(&o, &path, d->scope, range->start);
    const uint32_t end = d->body < d->bodies.count ? d->bodies.items[d->body].mark : d->marks.count;
    for (; d->mark < end && d->marks.items[d->mark].pc < range->end; d->mark++) {
        const Mark *m = &d->marks.items[d->mark];
        d->scope = m->scope;
        go_to(&o, &path, m->scope, m->pc < range->start ? range->start : m->pc);
    }
    go_to(&o, &path, NULL, range->end);
    close_blocks(cx, d, b);
}

/* ---- The unit ---- */

static void global(EmModule *em, const IrGlobal *g) {
    OneCx *cx = em->cx;
    struct Dbg *d = em->dbg;
    const Dcl *var = g->decl;
    const int symbol = me_find_sym(em->me, one_printf(cx->scratch, "_%s", g->symbol));
    if (!var || !var->name.len || symbol < 0 || em->me->syms[symbol].sec_idx < 0) return;
    DbgAttrs a = {0};
    dbg_string(&a, DBG_AT_name, arena_copy_bytes(cx->arena, var->name.ptr, var->name.len));
    const DebugEntry *type = dbg_type(d->types, g->ty, NULL, g->is_let);
    if (type) dbg_ref(&a, DBG_AT_type, type);
    if (g->linkage == IR_PUBLIC || g->linkage == IR_HIDDEN) dbg_flag(&a, DBG_AT_external);
    if (var->loc.line && var->file == cx->file) {
        dbg_number(&a, DBG_AT_decl_file, 0);
        dbg_number(&a, DBG_AT_decl_line, var->loc.line);
    }
    DebugAttribute *at = dbg_attr(&a, DBG_AT_location, DEBUG_FORM_STORAGE);
    at->length = (uint32_t)symbol;
    dbg_string(&a, DBG_AT_linkage_name, g->symbol);
    dbg_entry(cx, d->module, DBG_variable, &a);
}

DebugEntry *dbg_unit(EmModule *em) {
    struct Dbg *d = em->dbg;
    for (uint32_t i = 0; i < d->globals.count; i++) global(em, d->globals.items[i]);
    return d->unit;
}
