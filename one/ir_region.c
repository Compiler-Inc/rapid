/*
 * ir_region.c: see ir_region.h. What each instruction does to the regions is in ir_region_ops.def.
 *
 * An element is a value that is not Sendable, under all the names that only look at it: copies, borrows, addresses of its
 * parts. A region is a set of elements, with what they belong to and the places that sent it away. The state is worked
 * out block by block until nothing changes; at the borders of blocks only what is still used later is kept.
 */
#include "ir_region.h"

#include "dcl_sendable.h"
#include "ir_pass.h"
#include "race.h"

#include <stdlib.h>
#include <string.h>

typedef enum Does {
    DOES_NONE = 0, DOES_FRESH, DOES_THROUGH, DOES_JOIN, DOES_USE, DOES_USE_JOIN, DOES_LOAD, DOES_STORE, DOES_FIELD,
    DOES_CLOSURE, DOES_CALL, DOES_CHILD, DOES_CHILD_DONE, DOES_EXIT
} Does;
static const uint8_t does[IR_OP_COUNT] = {
#define REGION_OP(ID, what) [IR_##ID##_OP] = DOES_##what,
#include "ir_region_ops.def"
};
/* An instruction without a row is found here. */
enum {
#define REGION_OP(ID, what) HAS_ROW_##ID = 1,
#include "ir_region_ops.def"
#define IR_OP(ID, name, operands, results, attributes, flags) CHECKED_ROW_##ID = HAS_ROW_##ID,
#include "ir_ops.def"
};

/* ---- What a function has to tell ---- */

void ir_race_body(IrFunc *f, const TtBody *body) {
    f->race = ONE_NEW(f->module->cx->arena, IrRace);
    f->race->iso = body->iso;
    f->race->body = body;
}

void ir_race_call(IrFunc *f, IrRaceCall call) {
    if (f->race && call.callee) *ONE_PUSH(f->module->cx->arena, &f->race->calls) = call;
}

void ir_race_return(IrFunc *f, SrcLoc loc) {
    if (!f->race) return;
    f->race->returns++;
    f->race->returned = loc;
}

/* ---- Elements and regions ---- */

/* What a region belongs to. DOUBTED: a cast found a conformance that may belong to the actor of this code. The stock
 * compiler only warns when that goes away. */
typedef enum Owner { FREE = 0, DOUBTED, TASK, ACTOR } Owner;

typedef struct Elem {
    IrValue *root;
    Owner owner;                   /* from its own declaration or place; FREE if it only has what is put into it */
    DclIso actor;                  /* ACTOR */
    uint32_t like;                 /* the element that it is together with for good, itself if there is none */
    uint32_t group;                /* union-find: elements that some instruction may bring together */
    bool alone;                    /* memory that nothing else can reach: writing it as a whole starts a new life */
    bool doubtful;                 /* it is not known whether its type is Sendable */
    const IrBlock *seen;           /* the block that asked for it last */
    IrValue *put;                  /* what was stored there last */
} Elem;

typedef struct Sites { uint32_t count; const uint32_t *ids; } Sites;     /* ascending; never changed */

typedef struct Region {
    uint32_t parent;               /* itself: it still stands for a region */
    Owner owner;
    DclIso actor;
    uint32_t held;                 /* the element that gives the owner */
    uint32_t doubt;                /* an element whose type is not known well enough; NONE */
    Sites sent;
} Region;

typedef struct Site {              /* a value goes away */
    const IrInst *inst;
    uint32_t operand;
    bool reported;
} Site;

typedef struct Saved {             /* the state at the end of a block */
    bool done;
    uint32_t elem_count, region_count;
    uint32_t *elems, *regions_of;  /* the region number of each element */
    Region *regions;
    uint32_t **params;             /* by successor and parameter: a region number, NONE */
} Saved;

#define NONE UINT32_MAX
#define UNASKED (UINT32_MAX - 1u)

typedef struct Pass {
    OneCx *cx;
    IrFunc *f;
    Arena *arena;
    uint32_t *elem_of;             /* by value id; UNASKED */
    ONE_VEC(Elem) elems;
    ONE_VEC(Region) regions;       /* of the block that is being worked on */
    uint32_t *now;                 /* by element: its region here, NONE */
    ONE_VEC(uint32_t) touched;     /* elements with a region here */
    ONE_VEC(Site) sites;
    IrMap site_ids;                /* operand slot -> site */
    IrMap calls;                   /* callee -> index in race->calls */
    ONE_VEC(uint32_t) *live_in;    /* by block id: elements */
    Saved *saved;                  /* by block id */
    IrMap looked;                  /* a load for `_ = x` */
    Owner here;                    /* what the function itself runs on */
    IrMap types;                   /* type -> TyAnswer */
    bool report, bad, exit_reported;
} Pass;

static bool refuse_unknown(Pass *p, SrcLoc loc, const char *what) {
    p->bad = true;
    return one_refuse(p->cx, ONE_VERIFY, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, loc, "%s", what);
}

static TyAnswer sendable(Pass *p, const Ty *t) {
    if (!t) return TY_CANNOT_TELL;
    if (t->kind == TY_BUILTIN)
        return sv_eq_cstr(t->as.builtin, "RawPointer") || sv_eq_cstr(t->as.builtin, "NativeObject") ||
               sv_eq_cstr(t->as.builtin, "BridgeObject") ? TY_NO : TY_YES;
    const uint32_t known = id_map_get(&p->types, t);
    if (known != ID_MAP_NONE) return (TyAnswer)known;
    const TyAnswer a = dcl_sendable(p->cx, t, p->f->generics).answer;
    id_map_put(&p->types, t, (uint32_t)a);
    return a;
}

/* ---- Where things run ---- */

static bool is_actor(DclIsoKind k) { return k == DCL_ISO_GLOBAL_ACTOR || k == DCL_ISO_SELF || k == DCL_ISO_PARAM; }

/* Of a function there is one actor at most that is not global: its own. */
static bool same_actor(DclIso a, DclIso b) {
    return a.kind == DCL_ISO_GLOBAL_ACTOR ? b.kind == a.kind && a.actor == b.actor : is_actor(b.kind) && b.kind != DCL_ISO_GLOBAL_ACTOR;
}

typedef struct Place { DclIso iso; bool known, leaves, is_value; } Place;

static const IrValue *under(const IrValue *v) {
    while (v->def && does[v->def->op] == DOES_THROUGH) v = v->def->operands[0];
    return v;
}

static Place callee_place(Pass *p, const IrInst *call) {
    const IrRace *race = p->f->race;
    const uint32_t said = id_map_get(&p->calls, call->operands[0]);
    if (said != ID_MAP_NONE) return (Place){race->calls.items[said].to, true, race->calls.items[said].leaves, race->calls.items[said].is_value};
    const IrInst *def = under(call->operands[0])->def;
    const Dcl *d = NULL;
    if (def && def->op == IR_FUNCTION_REF_OP) {
        if (def->at.func->race) return (Place){def->at.func->race->iso, true, false, false};
        d = def->at.func->decl;
    } else if (def && (def->op == IR_CLASS_METHOD_OP || def->op == IR_WITNESS_METHOD_OP || def->op == IR_SUPER_METHOD_OP ||
                       def->op == IR_OBJC_METHOD_OP || def->op == IR_OBJC_SUPER_METHOD_OP)) {
        d = def->at.decl;
    }
    if (!d) return (Place){{.kind = DCL_ISO_NONE}, false, false, false};
    const DclIso iso = dcl_isolation(p->cx, d);
    return (Place){iso, iso.kind != DCL_ISO_UNKNOWN, false, false};
}

/* The closure inside thunks, which nobody wrote and which only change its type: each has it as the last capture, behind the
 * actor that it runs on if that is not known from its type. NULL: `v` is made another way. */
static const IrInst *made_closure(const IrValue *v) {
    const IrInst *d = under(v)->def;
    while (d && d->op == IR_PARTIAL_APPLY_OP && d->operand_count > ir_first_capture(d)) {
        const IrInst *ref = d->operands[0]->def, *held = under(d->operands[d->operand_count - 1u])->def;
        if (!ref || ref->op != IR_FUNCTION_REF_OP || ref->at.func->race || !held || held->op != IR_PARTIAL_APPLY_OP) break;
        d = held;
    }
    return d && d->op == IR_PARTIAL_APPLY_OP ? d : NULL;
}

/* The body of a closure that runs on the actor which the function itself runs on. */
static bool runs_on_ours(const Pass *p, const IrValue *function) {
    const IrInst *ref = function->def;
    const IrRace *body = ref && ref->op == IR_FUNCTION_REF_OP && !ref->at.func->decl ? ref->at.func->race : NULL;
    return p->here == ACTOR && body && is_actor(body->iso.kind) && same_actor(body->iso, p->f->race->iso);
}

/* ---- Making elements ---- */

static uint32_t elem(Pass *p, IrValue *v);

/* The parameter of a closure that holds what it captured; NULL for any other value. */
static const TtCapture *captured(const Pass *p, const IrValue *v) {
    const IrRace *race = p->f->race;
    if (v->def || v->block != p->f->blocks.items[0]) return NULL;
    const uint32_t count = v->block->params.count, captures = race->body->capture_count;
    return v->index + captures >= count && v->index < count ? &race->body->captures[v->index + captures - count] : NULL;
}

static bool param_is_sending(const Pass *p, const IrValue *v) {
    const IrSig *sig = p->f->sig;
    const uint32_t first = ir_sig_first_param(sig);
    if (v->index >= first) return v->index - first < sig->param_count && sig->params[v->index - first].sending;
    uint32_t at = 0;
    for (uint32_t i = 0; i < sig->result_count; i++)
        if (ir_conv_is_addr(sig->results[i].conv) && at++ == v->index) return sig->results[i].sending;
    return false;
}

/* A cast to `any P` looks for a conformance at run time, and may find one of an actor. Not so for protocols that ask for
 * Sendable, and those without a table. */
static bool finds_conformance(Pass *p, const Ty *to) {
    const Ty *inner = to ? ty_wrapped(p->cx, to) : NULL;
    if (inner) to = inner;
    if (!ty_is(to, TY_EXIST) || sendable(p, to) == TY_YES) return false;
    for (uint32_t i = 0; i < to->as.exist.proto_count; i++) if (!(to->as.exist.protos[i]->flags & DCL_F_MARKER)) return true;
    return false;
}

static void belongs(Pass *p, Elem *e) {
    const IrInst *d = e->root->def;
    if (!d) {
        const IrBlock *in = e->root->block;
        const IrInst *cast = in->preds.count ? in->preds.items[0]->last : NULL;
        if (cast && cast->op == IR_CHECKED_CAST_BR_OP && cast->at.succs[0].block == in && finds_conformance(p, cast->at.ty2))
            e->owner = DOUBTED;
        if (in != p->f->blocks.items[0]) return;
        if (param_is_sending(p, e->root)) {
            e->alone = e->root->is_addr;                     /* `inout sending`: a new value makes up for the one that went */
            return;
        }
        e->owner = p->here;
        e->actor = p->f->race->iso;
        return;
    }
    if ((d->op == IR_PARTIAL_APPLY_OP || d->op == IR_THIN_TO_THICK_OP) && runs_on_ours(p, d->operands[0])) {
        e->owner = ACTOR;                                    /* a closure belongs to its actor */
        e->actor = p->f->race->iso;
        return;
    }
    if (d->op == IR_UNCONDITIONAL_CAST_REF_OP && finds_conformance(p, d->at.ty2)) e->owner = DOUBTED;
    const Dcl *decl = NULL;
    if (d->op == IR_GLOBAL_ADDR_OP || d->op == IR_GLOBAL_INIT_ADDR_OP) decl = d->at.global->decl;
    if (d->op == IR_REF_ELEMENT_ADDR_OP) decl = d->at.decl;
    if (d->op == IR_ALLOC_STACK_OP) e->alone = true;
    if (!decl || dcl_is_unsafe(decl)) return;
    const DclIso iso = dcl_isolation(p->cx, decl);
    if (iso.kind == DCL_ISO_UNKNOWN) refuse_unknown(p, d->loc, "the isolation of a variable is not known");
    if (!is_actor(iso.kind)) return;
    e->owner = ACTOR;
    e->actor = iso;
}

static uint32_t new_elem(Pass *p, IrValue *v, bool doubtful) {
    Elem *e = ONE_PUSH(p->arena, &p->elems);
    *e = (Elem){.root = v, .doubtful = doubtful, .like = p->elems.count - 1u, .group = p->elems.count - 1u};
    belongs(p, e);
    return p->elems.count - 1u;
}

/* A box holds a variable that several can see: whatever is in it, it is not Sendable unless nobody can change it. */
static bool box_counts(Pass *p, IrValue *v, bool *doubtful) {
    const Ty *content = NULL;
    const TtCapture *c = captured(p, v);
    if (v->def && v->def->op == IR_ALLOC_BOX_OP) {
        const Dcl *var = v->def->at.decl;
        content = v->def->at.ty;
        if (!var || (ty_is(content, TY_REF) && content->as.ref.kind == TY_REF_WEAK && !race_is_kept(p->f->race->body, var))) return true;
        if (!(var->flags & DCL_F_LET) && !race_is_kept(p->f->race->body, var)) return true;
    } else if (c) {
        if (c->kind == TT_CAP_BOX && !(c->var && ((c->var->flags & DCL_F_LET) || race_is_kept(p->f->race->body, c->var)))) return true;
        if (c->kind == TT_CAP_WEAK && !race_is_kept(p->f->race->body, c->inner)) return true;
        content = c->type;
    } else {
        return true;
    }
    const TyAnswer a = sendable(p, content);
    *doubtful = a == TY_CANNOT_TELL;
    return a != TY_YES;
}

static bool is_box(const IrValue *v) {
    return !v->is_addr && ty_is(v->ty, TY_BUILTIN) && sv_eq_cstr(v->ty->as.builtin, "NativeObject");
}

static uint32_t find_elem(Pass *p, IrValue *v) {
    const IrInst *d = v->def;
    if (d && d->op == IR_STORE_BORROW_OP) return elem(p, d->operands[1]);
    if (d && does[d->op] == DOES_THROUGH && d->operand_count) {
        const uint32_t inside = elem(p, d->operands[0]);
        if (inside == NONE) return NONE;
        /* Reading a variable that others see is a use of the variable, whatever its type. */
        if (is_box(p->elems.items[inside].root)) return inside;
        if (v->ty == d->operands[0]->ty) return inside;
        const TyAnswer a = sendable(p, v->ty);
        return a == TY_YES ? NONE : inside;
    }
    if (d && d->op == IR_STRUCT_ELEMENT_ADDR_OP) {
        const uint32_t inside = elem(p, d->operands[0]);
        if (inside == NONE || is_box(p->elems.items[inside].root)) return inside;
        if (dcl_is_unsafe(d->at.decl)) return new_elem(p, v, false);
        return sendable(p, v->ty) == TY_YES ? NONE : inside;
    }
    if (is_box(v)) {
        bool doubtful = false;
        return box_counts(p, v, &doubtful) ? new_elem(p, v, doubtful) : NONE;
    }
    if (d && d->op == IR_START_ASYNC_LET_OP) return NONE;
    if (d && d->op == IR_BEGIN_APPLY_OP && v->index + 1u == d->result_count) return NONE;    /* its token */
    const TyAnswer a = sendable(p, v->ty);
    return a == TY_YES ? NONE : new_elem(p, v, a == TY_CANNOT_TELL);
}

static uint32_t elem(Pass *p, IrValue *v) {
    uint32_t *at = &p->elem_of[v->id];
    if (*at == UNASKED) {
        *at = NONE;
        *at = find_elem(p, v);
    }
    return *at;
}

/* ---- Regions of the current block ---- */

static uint32_t find(Pass *p, uint32_t r) {
    Region *all = p->regions.items;
    while (all[r].parent != r) r = all[r].parent = all[all[r].parent].parent;
    return r;
}

static uint32_t new_region(Pass *p) {
    const uint32_t r = p->regions.count;
    *ONE_PUSH(p->arena, &p->regions) = (Region){.parent = r, .doubt = NONE, .held = NONE};
    return r;
}

static void put(Pass *p, uint32_t e, uint32_t region) {
    if (p->now[e] == NONE) *ONE_PUSH(p->arena, &p->touched) = e;
    p->now[e] = region;
}

static void fresh(Pass *p, uint32_t e) {
    if (e == NONE) return;
    const uint32_t r = new_region(p);
    const Elem *x = &p->elems.items[e];
    p->regions.items[r].owner = x->owner;
    p->regions.items[r].actor = x->actor;
    if (x->owner != FREE) p->regions.items[r].held = e;
    if (x->doubtful) p->regions.items[r].doubt = e;
    put(p, e, r);
}

static uint32_t region(Pass *p, uint32_t e) {
    if (p->now[e] == NONE) {
        const uint32_t like = p->elems.items[e].like;
        if (like == e) fresh(p, e);
        else put(p, e, region(p, like));
    }
    return find(p, p->now[e]);
}

static Sites both(Pass *p, Sites a, Sites b) {
    if (!a.count || a.ids == b.ids) return b;
    if (!b.count) return a;
    uint32_t *out = ONE_NEW_N(p->arena, uint32_t, a.count + b.count), n = 0, i = 0, k = 0;
    while (i < a.count || k < b.count) {
        if (k == b.count || (i < a.count && a.ids[i] < b.ids[k])) out[n++] = a.ids[i++];
        else {
            if (i < a.count && a.ids[i] == b.ids[k]) i++;
            out[n++] = b.ids[k++];
        }
    }
    if (n == a.count) return a;
    return n == b.count ? b : (Sites){n, out};
}

static uint32_t join(Pass *p, uint32_t a, uint32_t b) {
    a = find(p, a);
    b = find(p, b);
    if (a == b) return a;
    Region *x = &p->regions.items[a], *y = &p->regions.items[b];
    if (y->owner > x->owner) { x->owner = y->owner; x->actor = y->actor; x->held = y->held; }
    if (x->doubt == NONE) x->doubt = y->doubt;
    x->sent = both(p, x->sent, y->sent);
    y->parent = a;
    return a;
}

/* ---- Messages ---- */

/* The stock compiler has two forms of the message: with the name of the value, or with its type where it finds none. */
static bool has_name(Pass *p, IrValue *v) {
    for (uint32_t steps = 0; steps < 64; steps++) {
        if (v->var) return true;
        const IrInst *d = v->def;
        if (!d) {
            if (v->block == p->f->blocks.items[0]) return false;
            const IrBlock *from = v->block->preds.count ? v->block->preds.items[0] : NULL;
            const IrSucc *to = from ? from->last->at.succs : NULL;
            for (uint32_t n = 0; from && n < from->last->at.succ_count; n++, to++) if (to->block == v->block) break;
            if (!from || to == from->last->at.succs + from->last->at.succ_count) return false;
            const uint32_t implicit = v->block->params.count - to->count;
            if (v->index < implicit) {
                if (from->last->op == IR_TRY_APPLY_OP) return false;
                v = from->last->operands[0];                 /* the content of an enum, a cast */
                continue;
            }
            v = from->last->operands[to->first + v->index - implicit];
            continue;
        }
        switch (d->op) {
        case IR_REF_ELEMENT_ADDR_OP: case IR_STRUCT_ELEMENT_ADDR_OP: case IR_STRUCT_EXTRACT_OP: return true;
        case IR_ALLOC_BOX_OP: return d->at.decl != NULL;
        case IR_ALLOC_STACK_OP: {
            if (d->at.decl) return true;
            const uint32_t e = elem(p, v);
            if (e == NONE || !p->elems.items[e].put) return false;
            v = p->elems.items[e].put;                       /* a temporary: whatever was put there */
            continue;
        }
        case IR_APPLY_OP: {                                  /* a property that is read through its getter */
            const IrInst *f = d->operands[0]->def;
            const Dcl *of = f && f->op == IR_FUNCTION_REF_OP ? f->at.func->decl : f && f->op == IR_CLASS_METHOD_OP ? f->at.decl : NULL;
            if (!of || of->kind != DCL_ACCESSOR || of->parent->kind != DCL_VAR || d->operand_count < 2) return false;
            v = d->operands[d->operand_count - 1];
            continue;
        }
        default: break;
        }
        const uint8_t what = does[d->op];
        if ((what != DOES_THROUGH && what != DOES_LOAD && d->op != IR_MOVE_VALUE_OP) || !d->operand_count) return false;
        v = d->operands[0];
    }
    return false;
}

/* `r`: what the value is part of. A type that nobody could judge makes no error, and one from a module that is imported
 * with @preconcurrency is excused. */
static void race(Pass *p, RaceId id, SrcLoc loc, const Region *r, uint32_t e) {
    bool ok;
    if (r->doubt != NONE) ok = race_unknown(p->cx, ONE_VERIFY, id, loc, "it cannot be told if a type is Sendable");
    else ok = race_type(p->cx, ONE_VERIFY, id, loc, (DclSendable){TY_NO, p->elems.items[e].root->ty});
    if (!ok) p->bad = true;
}

static RaceId id_of(Pass *p, IrValue *v) {
    return has_name(p, v) ? RACE_regionbasedisolation_named_send_yields_race : RACE_regionbasedisolation_type_send_yields_race;
}

/* The call or access in the closure that uses a capture first, looking into thunks around it. */
static SrcLoc use_inside(const IrInst *closure, uint32_t operand) {
    const IrFunc *body = closure->operands[0]->def && closure->operands[0]->def->op == IR_FUNCTION_REF_OP
                             ? closure->operands[0]->def->at.func : NULL;
    if (!body || !body->blocks.count) return closure->loc;
    const uint32_t captures = closure->operand_count - ir_first_capture(closure);
    const IrBlock *entry = body->blocks.items[0];
    if (entry->params.count < captures) return closure->loc;
    const IrValue *param = entry->params.items[entry->params.count - captures + operand - ir_first_capture(closure)];
    for (uint32_t b = 0; b < body->blocks.count; b++) {
        for (const IrInst *i = body->blocks.items[b]->first; i; i = i->next) {
            if (does[i->op] == DOES_NONE || !i->loc.line || does[i->op] == DOES_THROUGH || does[i->op] == DOES_LOAD) continue;
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *v = i->operands[k];
                while (v->def && (does[v->def->op] == DOES_THROUGH || does[v->def->op] == DOES_LOAD)) v = v->def->operands[0];
                if (v == param) return i->loc;
            }
        }
    }
    return closure->loc;
}

/* Where the closure names a capture first. */
static SrcLoc named_inside(const IrInst *closure, uint32_t operand) {
    const IrInst *ref = closure->operands[0]->def;
    const TtBody *body = ref && ref->op == IR_FUNCTION_REF_OP && ref->at.func->race ? ref->at.func->race->body : NULL;
    const uint32_t captures = closure->operand_count - ir_first_capture(closure);
    if (!body || body->capture_count != captures) return use_inside(closure, operand);
    return race_first_use(body, &body->captures[operand - ir_first_capture(closure)]);
}

/* ---- What instructions do ---- */

static void use(Pass *p, uint32_t e) {
    if (e == NONE) return;
    const uint32_t r = region(p, e);
    if (!p->report) return;
    const Sites sent = p->regions.items[r].sent;
    for (uint32_t i = 0; i < sent.count; i++) {
        Site *s = &p->sites.items[sent.ids[i]];
        if (s->reported) continue;
        s->reported = true;
        const SrcLoc loc = s->inst->op == IR_PARTIAL_APPLY_OP ? use_inside(s->inst, s->operand) : s->inst->loc;
        race(p, id_of(p, s->inst->operands[s->operand]), loc, &p->regions.items[r], elem(p, s->inst->operands[s->operand]));
    }
}

static uint32_t site(Pass *p, const IrInst *i, uint32_t operand) {
    const void *slot = &i->operands[operand];
    uint32_t id = id_map_get(&p->site_ids, slot);
    if (id != ID_MAP_NONE) return id;
    id = p->sites.count;
    *ONE_PUSH(p->arena, &p->sites) = (Site){.inst = i, .operand = operand};
    id_map_put(&p->site_ids, slot, id);
    return id;
}

/* A variable that is `nonisolated(unsafe)`, as a whole: nobody checks where it goes, or what happens to it afterwards. What
 * is read out of it into another variable, or a part of it, is checked as usual (measured). */
static bool is_unsafe(Pass *p, const IrValue *v) {
    for (uint32_t steps = 0; steps < 64; steps++) {
        if (v->var && dcl_is_unsafe(v->var)) return true;
        const TtCapture *cap = captured(p, v);
        if (cap && cap->var && dcl_is_unsafe(cap->var)) return true;
        const IrInst *d = v->def;
        if (v->var || !d) return false;
        if (d->op == IR_ALLOC_STACK_OP || d->op == IR_ALLOC_BOX_OP) {
            if (d->at.decl) return dcl_is_unsafe(d->at.decl);
            const uint32_t e = elem(p, d->results[0]);
            if (e == NONE || !p->elems.items[e].put) return false;
            v = p->elems.items[e].put;                       /* a temporary: whatever was put there */
            continue;
        }
        if ((does[d->op] != DOES_THROUGH && does[d->op] != DOES_LOAD && d->op != IR_MOVE_VALUE_OP) || !d->operand_count) return false;
        v = d->operands[0];
    }
    return false;
}

/* What belongs to somebody may not go. */
static bool may_go(Pass *p, const IrInst *i, uint32_t operand, uint32_t e, SrcLoc loc) {
    if (is_unsafe(p, i->operands[operand])) return false;
    const Region *r = &p->regions.items[region(p, e)];
    if (r->owner == FREE) return true;
    if (r->owner == DOUBTED) return false;
    Site *s = &p->sites.items[site(p, i, operand)];
    if (p->report && !s->reported) {
        const IrInst *def = under(i->operands[operand])->def;
        s->reported = true;
        race(p, ir_is_apply(i) && def && def->op == IR_PARTIAL_APPLY_OP ? RACE_regionbasedisolation_typed_tns_passed_sending_closure
                                                                       : id_of(p, i->operands[operand]), loc, r, e);
    }
    return false;
}

static void send(Pass *p, const IrInst *i, uint32_t operand, SrcLoc loc) {
    const uint32_t e = elem(p, i->operands[operand]);
    if (e == NONE || !may_go(p, i, operand, e, loc)) return;
    uint32_t *id = ONE_NEW(p->arena, uint32_t);
    *id = site(p, i, operand);
    Region *r = &p->regions.items[region(p, e)];
    r->sent = both(p, r->sent, (Sites){1, id});
}

static void use_operands(Pass *p, const IrInst *i, uint32_t first, uint32_t end) {
    for (uint32_t k = first; k < end; k++) use(p, elem(p, i->operands[k]));
}

/* The operands become one region, NONE if none of them counts. */
static uint32_t merge_operands(Pass *p, const IrInst *i, uint32_t first, uint32_t end, uint32_t into) {
    for (uint32_t k = first; k < end; k++) {
        const uint32_t e = elem(p, i->operands[k]);
        if (e == NONE) continue;
        const uint32_t r = region(p, e);
        into = into == NONE ? r : join(p, into, r);
    }
    return into;
}

static void give_results(Pass *p, IrValue *const *results, uint32_t count, uint32_t from) {
    for (uint32_t k = 0; k < count; k++) {
        const uint32_t e = elem(p, results[k]);
        if (e == NONE || p->elems.items[e].root != results[k]) continue;
        const uint32_t before = from == NONE ? NONE : find(p, from);
        fresh(p, e);
        if (before != NONE) join(p, before, p->now[e]);
    }
}

static void do_join(Pass *p, const IrInst *i) {
    const uint32_t own = ir_own_operands(i);
    use_operands(p, i, 0, own);
    give_results(p, i->results, i->result_count, merge_operands(p, i, 0, own, NONE));
}

/* Is it the memory as a whole, and not a part of it? */
static bool is_whole(const Pass *p, const IrValue *address, uint32_t e) {
    const IrValue *v = address;
    while (v != p->elems.items[e].root && v->def &&
           (v->def->op == IR_BEGIN_ACCESS_OP || v->def->op == IR_MARK_UNINIT_OP || v->def->op == IR_CHECK_NONCOPYABLE_OP))
        v = v->def->operands[0];
    return v == p->elems.items[e].root;
}

static void put_into(Pass *p, IrValue *address, uint32_t from) {
    const uint32_t e = elem(p, address);
    if (e == NONE) return;
    if (p->elems.items[e].alone && is_whole(p, address, e)) {
        const uint32_t before = from == NONE ? NONE : find(p, from);
        fresh(p, e);
        if (before != NONE) join(p, before, p->now[e]);
        return;
    }
    use(p, e);
    if (from != NONE) join(p, from, region(p, e));
}

static bool is_cast(const IrInst *i) { return i->op == IR_UNCONDITIONAL_CAST_OP || i->op == IR_CHECKED_CAST_ADDR_BR_OP; }

static void do_store(Pass *p, const IrInst *i) {
    const uint32_t from = elem(p, i->operands[0]), to = elem(p, i->operands[1]);
    use(p, from);
    if (to != NONE) p->elems.items[to].put = i->operands[0];
    put_into(p, i->operands[1], from == NONE ? NONE : region(p, from));
    if (to == NONE || !is_cast(i) || !finds_conformance(p, i->at.ty2)) return;
    Region *r = &p->regions.items[region(p, to)];
    if (r->owner == FREE) { r->owner = DOUBTED; r->held = to; }
}

static void do_load(Pass *p, const IrInst *i) {
    const uint32_t from = elem(p, i->operands[0]);
    if (id_map_get(&p->looked, i) == ID_MAP_NONE) use(p, from);
    give_results(p, i->results, i->result_count, from == NONE ? NONE : region(p, from));
}

/* A `let` of a Sendable type can be read by anybody at any time. */
static void do_field(Pass *p, const IrInst *i) {
    const uint32_t base = elem(p, i->operands[0]), e = elem(p, i->results[0]);
    const bool is_let = i->at.decl && (i->at.decl->flags & DCL_F_LET);
    if (i->op == IR_STRUCT_ELEMENT_ADDR_OP) {
        if (e != NONE && p->elems.items[e].root == i->results[0]) fresh(p, e);
        return;
    }
    if (e == NONE) {
        if (i->op == IR_STRUCT_EXTRACT_OP || !is_let) use(p, base);
        return;
    }
    if ((i->at.decl && dcl_is_unsafe(i->at.decl)) || p->elems.items[e].owner != FREE) { fresh(p, e); return; }
    use(p, base);
    give_results(p, i->results, 1, base == NONE ? NONE : region(p, base));
}

/* A capture whose variable is `nonisolated(unsafe)` ties the closure to nothing. */
static bool holds_unsafe(const IrInst *closure, uint32_t operand) {
    const IrInst *ref = closure->operands[0]->def;
    const TtBody *body = ref && ref->op == IR_FUNCTION_REF_OP && ref->at.func->race ? ref->at.func->race->body : NULL;
    if (!body || body->capture_count != closure->operand_count - ir_first_capture(closure)) return false;
    const Dcl *var = body->captures[operand - ir_first_capture(closure)].var;
    return var && dcl_is_unsafe(var);
}

/* The region of everything that a closure captured. */
static uint32_t merge_captures(Pass *p, const IrInst *closure, uint32_t into) {
    for (uint32_t k = ir_first_capture(closure); k < closure->operand_count; k++)
        if (!holds_unsafe(closure, k)) into = merge_operands(p, closure, k, k + 1u, into);
    return into;
}

/* The message for a child stands where the variable is named, that for a closure of another actor at its use there. */
static void send_captures(Pass *p, const IrInst *closure, bool is_child) {
    for (uint32_t k = ir_first_capture(closure); k < closure->operand_count; k++)
        if (!holds_unsafe(closure, k)) send(p, closure, k, is_child ? named_inside(closure, k) : use_inside(closure, k));
}

static void do_closure(Pass *p, const IrInst *i) {
    const uint32_t first = ir_first_capture(i);
    const uint32_t made = elem(p, i->results[0]);
    const IrInst *ref = i->operands[0]->def;
    const IrRace *body = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func->race : NULL;
    /* The body of another actor, Sendable or not: what it captured goes there. */
    if (body && is_actor(body->iso.kind) && !(p->here == ACTOR && same_actor(body->iso, p->f->race->iso))) {
        use_operands(p, i, first, i->operand_count);
        send_captures(p, i, false);
        fresh(p, made);
        return;
    }
    if (made == NONE) return;                                /* a Sendable closure: race_tree.c looks at what it captures */
    use_operands(p, i, first, i->operand_count);
    if (runs_on_ours(p, i->operands[0]) && body->iso.kind == DCL_ISO_GLOBAL_ACTOR) {
        fresh(p, made);                                      /* what it captured does not belong to the actor (measured) */
        return;
    }
    const uint32_t callee = elem(p, i->operands[0]);
    give_results(p, i->results, 1, merge_captures(p, i, callee == NONE ? NONE : region(p, callee)));
}

/* Closures that run where the code around them runs may be handed to anybody: they come back to it. */
static bool runs_here(const Pass *p, const IrValue *v) {
    const IrInst *d = made_closure(v);
    return d && runs_on_ours(p, d->operands[0]);
}

/* A function value and what goes through it stay apart (measured): neither the arguments nor the results of `f(x)` are tied
 * to what f captured. */
static void do_call(Pass *p, const IrInst *i) {
    const IrSig *sig = ir_call_sig(p->cx, i, p->f->generics);
    const uint32_t own = ir_own_operands(i);
    if (!sig) { refuse_unknown(p, i->loc, "the signature of a call is not known"); return; }
    const Place to = callee_place(p, i);
    const bool on_actor = p->here == ACTOR, same = to.known && on_actor && is_actor(to.iso.kind) && !to.leaves;
    /* An async function without an actor runs on none, wherever it is called. What it gets comes back when it is done. */
    const bool off = on_actor && to.known && !to.leaves && sig->async && !sig->caller_iso && to.iso.kind == DCL_ISO_NONE;
    const uint32_t outs = ir_sig_first_param(sig);
    use_operands(p, i, 0, own);
    uint32_t together = NONE;
    if (to.leaves || off) {
        for (uint32_t k = 1 + outs; k < own; k++) {
            const uint32_t e = elem(p, i->operands[k]);
            if (e == NONE) continue;
            if (to.leaves) send(p, i, k, i->loc);
            else (void)may_go(p, i, k, e, i->loc);
        }
    } else {
        for (uint32_t k = 1 + outs; k < own; k++) {
            const IrSlotTy *slot = ir_arg_slot(sig, k - 1);
            const uint32_t e = elem(p, i->operands[k]);
            if (e == NONE || (slot && slot->sending)) continue;
            const uint32_t r = region(p, e);
            together = together == NONE ? r : join(p, together, r);
        }
        for (uint32_t k = 1 + outs; k < own; k++) {
            const IrSlotTy *slot = ir_arg_slot(sig, k - 1);
            const uint32_t e = elem(p, i->operands[k]);
            if (e == NONE || !slot || !slot->sending || slot->conv == IR_INDIRECT_INOUT || runs_here(p, i->operands[k])) continue;
            if (!same) send(p, i, k, i->loc);
        }
    }
    if (same && !to.is_value) {                              /* the actor may keep what it got, and gives out what it has */
        const uint32_t r = new_region(p);
        p->regions.items[r].owner = ACTOR;
        p->regions.items[r].actor = to.iso;
        together = together == NONE ? r : join(p, together, r);
    }
    uint32_t direct = 0, indirect = 0;
    IrValue *const *results = i->op == IR_TRY_APPLY_OP ? i->at.succs[0].block->params.items : i->results;
    for (uint32_t k = 0; k < sig->result_count; k++) {
        const IrSlotTy *slot = &sig->results[k];
        const uint32_t from = slot->sending ? NONE : together;
        IrValue *into = ir_conv_is_addr(slot->conv) ? i->operands[1 + indirect++] : results[direct++];
        if (into->is_addr) put_into(p, into, from);
        else give_results(p, &into, 1, from);
        const uint32_t e = elem(p, into);
        if (e != NONE && !slot->sending && to.leaves && p->report) {
            race(p, RACE_rbi_isolation_crossing_result, i->loc, &p->regions.items[region(p, e)], e);
        }
    }
    for (uint32_t k = direct; i->op == IR_BEGIN_APPLY_OP && k + 1 < i->result_count; k++) give_results(p, &i->results[k], 1, together);
    if (i->op == IR_TRY_APPLY_OP && i->at.succ_count > 1) give_results(p, i->at.succs[1].block->params.items, sig->error && !ir_sig_error_addr(sig) ? 1 : 0, together);
}

/* The closure of an `async let`. NULL: it captures nothing, or is not made here. */
static const IrInst *child_closure(const IrInst *start) {
    return start && start->op == IR_START_ASYNC_LET_OP ? made_closure(start->operands[0]) : NULL;
}

/* The child has what its closure captured until somebody has waited for it. */
static void do_child(Pass *p, const IrInst *i) {
    const IrInst *closure = child_closure(i);
    if (!closure) return;
    use_operands(p, closure, ir_first_capture(closure), closure->operand_count);
    send_captures(p, closure, true);
}

static void do_child_done(Pass *p, const IrInst *i) {
    const IrInst *closure = child_closure(i->operands[0]->def);
    if (!closure) return;
    for (uint32_t k = 0; k < p->touched.count; k++) {
        Region *r = &p->regions.items[region(p, p->touched.items[k])];
        uint32_t *left = NULL, n = 0;
        for (uint32_t s = 0; s < r->sent.count; s++) {
            const bool gone = p->sites.items[r->sent.ids[s]].inst == closure;
            if (gone && !left) {
                left = ONE_NEW_N(p->arena, uint32_t, r->sent.count);
                if (s) memcpy(left, r->sent.ids, s * sizeof(*left));
            }
            if (gone) continue;
            if (left) left[n] = r->sent.ids[s];
            n++;
        }
        if (left) r->sent = (Sites){n, left};
    }
}

static void must_be_free(Pass *p, uint32_t e, IrValue *v, SrcLoc loc) {
    use(p, e);                                               /* it may have gone away already: the place where it went is to blame */
    const Region *r = &p->regions.items[region(p, e)];
    if (!p->report || r->owner <= DOUBTED || p->exit_reported) return;
    p->exit_reported = true;
    race(p, id_of(p, v), loc, r, e);
}

/* What a function promises to give away has to be its own. Several share the end of the function, and one message. So does a single expression without the word. */
static SrcLoc place_of_return(const Pass *p) {
    const IrRace *race = p->f->race;
    const uint32_t file = p->cx->file;
    if (race->returns != 1 || !race->returned.line || file == ONE_NO_FILE) return p->f->end;
    const StrView text = p->cx->module->files[file].text;
    const uint32_t at = race->returned.offset;
    return at < text.len && text.len - at >= 6 && !memcmp(text.ptr + at, "return", 6) ? race->returned : p->f->end;
}

static void do_exit(Pass *p, const IrInst *i) {
    use_operands(p, i, 0, i->operand_count);
    const IrSig *sig = p->f->sig;
    IrValue *const *params = p->f->blocks.items[0]->params.items;
    if (i->op == IR_RETURN_OP) {
        uint32_t direct = 0, indirect = 0;
        for (uint32_t k = 0; k < sig->result_count; k++) {
            IrValue *v = ir_conv_is_addr(sig->results[k].conv) ? params[indirect++] : i->operands[direct++];
            const uint32_t e = elem(p, v);
            if (e != NONE && sig->results[k].sending) {
                const IrValue *check = v->is_addr && p->elems.items[e].put ? p->elems.items[e].put : v;
                if (!is_unsafe(p, v) && !is_unsafe(p, check)) must_be_free(p, e, v, place_of_return(p));
            }
        }
    }
    const uint32_t first = ir_sig_first_param(sig);
    for (uint32_t k = 0; k < sig->param_count; k++) {
        if (!sig->params[k].sending || sig->params[k].conv != IR_INDIRECT_INOUT) continue;
        const uint32_t e = elem(p, params[first + k]);
        if (e != NONE) must_be_free(p, e, params[first + k], p->f->end);
    }
}

static void step(Pass *p, const IrInst *i) {
    switch ((Does)does[i->op]) {
    case DOES_NONE: case DOES_THROUGH: break;
    case DOES_FRESH: give_results(p, i->results, i->result_count, NONE); break;
    case DOES_JOIN: do_join(p, i); break;
    case DOES_USE: use_operands(p, i, 0, ir_own_operands(i)); break;
    case DOES_USE_JOIN: use_operands(p, i, 0, ir_own_operands(i)); (void)merge_operands(p, i, 0, ir_own_operands(i), NONE); break;
    case DOES_LOAD: do_load(p, i); break;
    case DOES_STORE: do_store(p, i); break;
    case DOES_FIELD: do_field(p, i); break;
    case DOES_CLOSURE: do_closure(p, i); break;
    case DOES_CALL: do_call(p, i); break;
    case DOES_CHILD: do_child(p, i); break;
    case DOES_CHILD_DONE: do_child_done(p, i); break;
    case DOES_EXIT: do_exit(p, i); break;
    }
}

/* ---- Blocks ---- */

/* Values that some instruction may bring together form a group; more than needed does no harm. Whatever is in a group can
 * lead to the rest of it, even a value that is not named any more: `link(a, x)` on one way, `link(b, x)` on the other, and
 * where the ways meet a and b are one region. So its elements are kept as long as one of them is still used. */
static uint32_t group(Pass *p, uint32_t e) {
    Elem *all = p->elems.items;
    while (all[e].group != e) e = all[e].group = all[all[e].group].group;
    return e;
}

static void add_to_group(Pass *p, uint32_t *with, IrValue *v) {
    const uint32_t e = elem(p, v);
    if (e == NONE) return;
    if (*with == NONE) *with = group(p, e);
    else p->elems.items[group(p, e)].group = *with;
}

static void group_edges(Pass *p, const IrInst *last) {
    for (uint32_t n = 0; n < last->at.succ_count; n++) {
        const IrSucc *to = &last->at.succs[n];
        const uint32_t implicit = to->block->params.count - to->count;
        for (uint32_t a = 0; a < to->block->params.count; a++) {
            uint32_t with = NONE;
            add_to_group(p, &with, to->block->params.items[a]);
            for (uint32_t k = 0; a < implicit && k < last->operand_count; k++) add_to_group(p, &with, last->operands[k]);
            if (a >= implicit) add_to_group(p, &with, last->operands[to->first + a - implicit]);
        }
    }
}

static void group_elements(Pass *p, IrBlock *const *order, uint32_t count) {
    uint32_t given = NONE;
    for (uint32_t k = 0; k < order[0]->params.count; k++) add_to_group(p, &given, order[0]->params.items[k]);
    for (uint32_t b = 0; b < count; b++) {
        for (const IrInst *i = order[b]->first; i; i = i->next) {
            const Does what = (Does)does[i->op];
            uint32_t with = NONE;
            if (what == DOES_JOIN || what == DOES_USE_JOIN || what == DOES_LOAD || what == DOES_STORE || what == DOES_FIELD ||
                what == DOES_CLOSURE || what == DOES_CALL) {
                for (uint32_t k = 0; k < i->operand_count; k++) add_to_group(p, &with, i->operands[k]);
                for (uint32_t k = 0; k < i->result_count; k++) add_to_group(p, &with, i->results[k]);
            }
        }
        group_edges(p, order[b]->last);
    }
}

/* A value that is together with an older one at the end of the block that makes it stays so, since only memory can be
 * filled anew: the older one is enough. */
static uint32_t eldest(Pass *p, uint32_t e) {
    Elem *all = p->elems.items;
    while (all[e].like != e) e = all[e].like = all[all[e].like].like;
    return e;
}

static void find_eldest(Pass *p, const IrBlock *b, uint32_t *held, const IrBlock **held_in) {
    for (const IrInst *i = b->first; i; i = i->next) {
        if (does[i->op] != DOES_LOAD && i->op != IR_STORE_OP && i->op != IR_MOVE_VALUE_OP && i->op != IR_UPCAST_OP) continue;
        const uint32_t from = elem(p, i->operands[0]);
        const uint32_t to = elem(p, i->op == IR_STORE_OP ? i->operands[1] : i->results[0]);
        if (from == NONE || to == NONE || from == to) continue;
        const bool from_memory = p->elems.items[from].alone, to_memory = p->elems.items[to].alone;
        uint32_t old = !from_memory ? eldest(p, from) : held_in[from] == b ? held[from] : NONE;
        if (!to_memory && old != NONE && p->elems.items[to].root->def == i && p->elems.items[to].owner == FREE &&
            !p->elems.items[to].doubtful) p->elems.items[to].like = old;
        if (old == NONE && !to_memory) old = to;
        if (from_memory && old != NONE) { held[from] = old; held_in[from] = b; }
        if (to_memory && i->op == IR_STORE_OP && is_whole(p, i->operands[1], to)) { held[to] = old; held_in[to] = old == NONE ? NULL : b; }
    }
}

typedef struct Use { uint32_t group; IrBlock *block; } Use;

static int by_group(const void *a, const void *b) {
    const Use *x = a, *y = b;
    return x->group != y->group ? (x->group < y->group ? -1 : 1) : x->block->id < y->block->id ? -1 : x->block->id > y->block->id;
}

typedef ONE_VEC(Use) Uses;

static void note_use(Pass *p, Uses *uses, const IrBlock **noted, IrValue *v, IrBlock *b) {
    const uint32_t e = elem(p, v);
    if (e == NONE || noted[group(p, e)] == b) return;
    noted[group(p, e)] = b;
    *ONE_PUSH(p->arena, uses) = (Use){group(p, e), b};
}

/* The elements that are kept at the start of each block: made on every way to it, of a group that is used there or later. */
static void liveness(Pass *p, IrBlock *const *order, uint32_t count, uint32_t blocks) {
    const uint32_t elems = p->elems.count;
    const IrDom *dom = ir_dom(p->f, p->arena);
    Uses uses = {0};
    const IrBlock **noted = ONE_NEW_N(p->arena, const IrBlock *, elems + 1), **held_in = ONE_NEW_N(p->arena, const IrBlock *, elems + 1);
    uint32_t *held = ONE_NEW_N(p->arena, uint32_t, elems + 1), edges = 1;
    group_elements(p, order, count);
    for (uint32_t b = 0; b < count; b++) {
        edges += order[b]->preds.count + 1u;
        for (const IrInst *i = order[b]->first; i; i = i->next) {
            if (does[i->op] == DOES_NONE && !(ir_op_info[i->op].flags & IR_OPF_TERM)) continue;
            const IrInst *from = i->op == IR_START_ASYNC_LET_OP && child_closure(i) ? child_closure(i) : i;
            for (uint32_t k = 0; k < from->operand_count; k++) note_use(p, &uses, noted, from->operands[k], order[b]);
            if (does[i->op] != DOES_EXIT) continue;
            for (uint32_t k = 0; k < order[0]->params.count; k++)
                if (order[0]->params.items[k]->is_addr) note_use(p, &uses, noted, order[0]->params.items[k], order[b]);
        }
        find_eldest(p, order[b], held, held_in);
    }
    if (uses.count) qsort(uses.items, uses.count, sizeof(Use), by_group);

    /* Where each group is still used: a list of blocks, from the uses back to where the first of its elements is made. */
    IrBlock **stack = ONE_NEW_N(p->arena, IrBlock *, edges), **first = ONE_NEW_N(p->arena, IrBlock *, elems + 1);
    uint32_t *start = ONE_NEW_N(p->arena, uint32_t, elems + 1), *length = ONE_NEW_N(p->arena, uint32_t, elems + 1);
    uint32_t *stamp = ONE_NEW_N(p->arena, uint32_t, blocks + 1);
    ONE_VEC(IrBlock *) wanted = {0};
    for (uint32_t e = 0; e < elems; e++) {
        const uint32_t g = group(p, e);
        IrBlock *made = p->elems.items[e].root->block;
        first[g] = first[g] && first[g] != made && !ir_dominates(dom, made, first[g]) && !ir_dominates(dom, first[g], made) ? order[0]
                 : first[g] && ir_dominates(dom, first[g], made) ? first[g] : made;
    }
    for (uint32_t u = 0, end; u < uses.count; u = end) {
        const uint32_t g = uses.items[u].group;
        start[g] = wanted.count;
        for (end = u; end < uses.count && uses.items[end].group == g; end++) {
            uint32_t depth = 0;
            stack[depth++] = uses.items[end].block;
            while (depth) {
                IrBlock *at = stack[--depth];
                if (at == first[g] || stamp[at->id] == g + 1u) continue;
                stamp[at->id] = g + 1u;
                *ONE_PUSH(p->arena, &wanted) = at;
                for (uint32_t k = 0; k < at->preds.count; k++) stack[depth++] = at->preds.items[k];
            }
        }
        length[g] = wanted.count - start[g];
    }
    for (uint32_t e = 0; e < elems; e++) {
        const uint32_t g = group(p, e);
        const IrBlock *made = p->elems.items[e].root->block;
        if (eldest(p, e) != e) continue;
        for (uint32_t k = 0; k < length[g]; k++) {
            IrBlock *at = wanted.items[start[g] + k];
            if (at != made && ir_dominates(dom, made, at)) *ONE_PUSH(p->arena, &p->live_in[at->id]) = e;
        }
    }
}

static void clear(Pass *p) {
    for (uint32_t k = 0; k < p->touched.count; k++) p->now[p->touched.items[k]] = NONE;
    p->touched.count = 0;
    p->regions.count = 0;
}

/* The start of a block: two elements are together if any way in brings them together. */
static void enter(Pass *p, const IrBlock *b) {
    clear(p);
    if (b == p->f->blocks.items[0]) {
        for (uint32_t k = 0; k < b->params.count; k++) {
            const uint32_t e = elem(p, b->params.items[k]);
            if (e != NONE) fresh(p, e);
        }
        /* What the caller gave is one region, as far as it did not give it away. */
        uint32_t all = NONE;
        for (uint32_t k = 0; k < b->params.count; k++) {
            const uint32_t e = elem(p, b->params.items[k]);
            if (e == NONE || p->elems.items[e].owner == FREE) continue;
            all = all == NONE ? p->now[e] : join(p, all, p->now[e]);
        }
        return;
    }
    for (uint32_t k = 0; k < b->preds.count; k++) {
        const Saved *s = &p->saved[b->preds.items[k]->id];
        if (!s->done) continue;
        const uint32_t base = p->regions.count;
        for (uint32_t r = 0; r < s->region_count; r++) {
            const uint32_t n = new_region(p);
            const uint32_t parent = p->regions.items[n].parent;
            p->regions.items[n] = s->regions[r];
            p->regions.items[n].parent = parent;
        }
        for (uint32_t e = 0; e < s->elem_count; e++) {
            const uint32_t x = s->elems[e], r = base + s->regions_of[e];
            if (p->now[x] == NONE) put(p, x, r);
            else (void)join(p, p->now[x], r);
        }
        const IrInst *last = b->preds.items[k]->last;
        for (uint32_t n = 0; n < last->at.succ_count; n++) {
            if (last->at.succs[n].block != b || !s->params[n]) continue;
            for (uint32_t a = 0; a < b->params.count; a++) {
                const uint32_t x = elem(p, b->params.items[a]), r = s->params[n][a];
                if (x == NONE) continue;
                if (p->now[x] == NONE) fresh(p, x);
                if (r != NONE) (void)join(p, p->now[x], base + r);
            }
        }
    }
}

/* What flows along an edge into parameter `a` of the successor. */
static uint32_t along(Pass *p, const IrInst *last, uint32_t n, uint32_t a) {
    const IrSucc *s = &last->at.succs[n];
    IrValue *param = s->block->params.items[a];
    const uint32_t implicit = s->block->params.count - s->count;
    if (elem(p, param) == NONE) return NONE;
    if (a >= implicit) {
        const uint32_t e = elem(p, last->operands[s->first + a - implicit]);
        use(p, e);
        return e == NONE ? NONE : region(p, e);
    }
    if (last->op == IR_TRY_APPLY_OP) {
        const uint32_t e = elem(p, param);
        return p->now[e] == NONE ? NONE : region(p, e);
    }
    const uint32_t e = last->operand_count ? elem(p, last->operands[0]) : NONE;
    use(p, e);
    return e == NONE ? NONE : region(p, e);
}

/* Gives regions small numbers in the order in which they are met, so that equal states look equal. */
static uint32_t number(Pass *p, uint32_t *of, Saved *s, uint32_t r) {
    r = find(p, r);
    if (of[r] == NONE) {
        of[r] = s->region_count;
        s->regions[s->region_count++] = p->regions.items[r];
    }
    return of[r];
}

static bool same_state(const Saved *a, const Saved *b, const IrInst *last) {
    if (!a->done || a->elem_count != b->elem_count || a->region_count != b->region_count) return false;
    if (a->elem_count && memcmp(a->regions_of, b->regions_of, a->elem_count * sizeof(uint32_t))) return false;
    for (uint32_t r = 0; r < a->region_count; r++) {
        const Region *x = &a->regions[r], *y = &b->regions[r];
        if (x->owner != y->owner || x->sent.count != y->sent.count) return false;
        if (x->sent.count && memcmp(x->sent.ids, y->sent.ids, x->sent.count * sizeof(uint32_t))) return false;
    }
    for (uint32_t n = 0; n < last->at.succ_count; n++) {
        const uint32_t count = last->at.succs[n].block->params.count;
        if (count && memcmp(a->params[n], b->params[n], count * sizeof(uint32_t))) return false;
    }
    return true;
}

static bool leave(Pass *p, const IrBlock *b) {
    const IrInst *last = b->last;
    uint32_t **flows = ONE_NEW_N(p->arena, uint32_t *, last->at.succ_count + 1), wanted = 0, args = 0;
    for (uint32_t n = 0; n < last->at.succ_count; n++) {
        const IrBlock *to = last->at.succs[n].block;
        flows[n] = ONE_NEW_N(p->arena, uint32_t, to->params.count + 1);
        for (uint32_t a = 0; a < to->params.count; a++) flows[n][a] = along(p, last, n, a);
        wanted += p->live_in[to->id].count;
        args += to->params.count;
    }
    Saved s = {.done = true, .params = flows};
    s.elems = ONE_NEW_N(p->arena, uint32_t, wanted + 1);
    s.regions_of = ONE_NEW_N(p->arena, uint32_t, wanted + 1);
    for (uint32_t n = 0; n < last->at.succ_count; n++) {
        const IrBlock *to = last->at.succs[n].block;
        for (uint32_t k = 0; k < p->live_in[to->id].count; k++) {
            const uint32_t e = p->live_in[to->id].items[k];
            if (p->elems.items[e].seen == b) continue;
            p->elems.items[e].seen = b;
            s.elems[s.elem_count++] = e;
            (void)region(p, e);
        }
    }
    for (uint32_t k = 0; k < s.elem_count; k++) p->elems.items[s.elems[k]].seen = NULL;
    s.regions = ONE_NEW_N(p->arena, Region, s.elem_count + args + 1);
    uint32_t *of = ONE_NEW_N(p->arena, uint32_t, p->regions.count + 1);
    memset(of, 0xff, p->regions.count * sizeof(*of));
    for (uint32_t k = 0; k < s.elem_count; k++) s.regions_of[k] = number(p, of, &s, p->now[s.elems[k]]);
    for (uint32_t n = 0; n < last->at.succ_count; n++) {
        for (uint32_t a = 0; a < last->at.succs[n].block->params.count; a++)
            if (flows[n][a] != NONE) flows[n][a] = number(p, of, &s, flows[n][a]);
    }
    if (same_state(&p->saved[b->id], &s, last)) return false;
    p->saved[b->id] = s;
    return true;
}

static void run_block(Pass *p, const IrBlock *b) {
    enter(p, b);
    for (const IrInst *i = b->first; i; i = i->next) step(p, i);
}

/* ---- The function ---- */

/* Most functions send nothing anywhere. */
static bool sends_something(Pass *p) {
    const IrSig *own = p->f->sig;
    for (uint32_t k = 0; k < own->result_count; k++) if (own->results[k].sending) return true;
    for (uint32_t k = 0; k < own->param_count; k++) if (own->params[k].sending && own->params[k].conv == IR_INDIRECT_INOUT) return true;
    for (uint32_t c = 0; c < p->f->race->calls.count; c++) if (p->f->race->calls.items[c].leaves) return true;
    for (uint32_t b = 0; b < p->f->blocks.count; b++) {
        for (const IrInst *i = p->f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_START_ASYNC_LET_OP) return true;
            if (i->op == IR_PARTIAL_APPLY_OP) {
                const IrInst *ref = i->operands[0]->def;
                const IrRace *body = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func->race : NULL;
                if (body && is_actor(body->iso.kind)) return true;
            }
            if (!ir_is_apply(i) || !ty_is(i->operands[0]->ty, TY_LFUNC)) continue;
            const IrSig *sig = i->operands[0]->ty->as.lfunc;
            if (sig->async && p->here == ACTOR) return true;
            for (uint32_t k = 0; k < sig->param_count; k++) if (sig->params[k].sending) return true;
        }
    }
    return false;
}

/* What another module wrote was checked there. */
static bool is_ours(const TtBody *body) {
    while (body->outer && !body->decl) body = body->outer;
    return !body->decl || !body->decl->image;
}

bool ir_region_pass(IrModule *m, IrFunc *f) {
    OneCx *cx = m->cx;
    if (!f->race || !race_counts(cx, RACE_regionbasedisolation_named_send_yields_race) || !f->blocks.count || !is_ours(f->race->body)) return true;
    Pass p = {.cx = cx, .f = f, .arena = cx->scratch};
    p.here = is_actor(f->race->iso.kind) ? ACTOR : TASK;
    if (!sends_something(&p)) return true;
    if (f->race->iso.kind == DCL_ISO_UNKNOWN) return refuse_unknown(&p, f->loc, "the isolation of a function is not known");
    p.types.arena = p.looked.arena = p.site_ids.arena = p.calls.arena = p.arena;
    p.elem_of = ONE_NEW_N(p.arena, uint32_t, f->value_count + 1);
    for (uint32_t i = 0; i < f->value_count; i++) p.elem_of[i] = UNASKED;
    for (uint32_t i = 0; i < f->race->calls.count; i++) id_map_put(&p.calls, f->race->calls.items[i].callee, i);

    ir_preds(f);
    uint32_t count = 0, blocks = 0;
    IrBlock *const *order = ir_order(f, p.arena, &count);
    for (uint32_t b = 0; b < f->blocks.count; b++) if (f->blocks.items[b]->id >= blocks) blocks = f->blocks.items[b]->id + 1u;
    p.saved = ONE_NEW_N(p.arena, Saved, blocks + 1);
    p.live_in = one_alloc(p.arena, sizeof(*p.live_in) * (blocks + 1u));
    for (uint32_t b = 0; b < count; b++) {                   /* every element is made before the first block is run */
        for (uint32_t k = 0; k < order[b]->params.count; k++) (void)elem(&p, order[b]->params.items[k]);
        for (IrInst *i = order[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->result_count; k++) (void)elem(&p, i->results[k]);
            const IrInst *load = i->op == IR_FIX_LIFETIME_OP ? under(i->operands[0])->def : NULL;
            if (load && (load->op == IR_LOAD_OP || load->op == IR_LOAD_BORROW_OP)) id_map_put(&p.looked, load, 1);
        }
    }
    /* A closure that has a variable sees every value that it gets. */
    for (uint32_t b = 0; b < count; b++) {
        for (const IrInst *i = order[b]->first; i; i = i->next) {
            for (uint32_t k = i->op == IR_PARTIAL_APPLY_OP ? ir_first_capture(i) : i->operand_count; k < i->operand_count; k++) {
                const uint32_t e = elem(&p, i->operands[k]);
                if (e != NONE) p.elems.items[e].alone = false;
            }
        }
    }
    p.now = ONE_NEW_N(p.arena, uint32_t, p.elems.count + 1);
    memset(p.now, 0xff, (p.elems.count + 1u) * sizeof(*p.now));
    liveness(&p, order, count, blocks);

    bool *waits = ONE_NEW_N(p.arena, bool, blocks + 1);
    for (uint32_t b = 0; b < count; b++) waits[order[b]->id] = true;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < count; b++) {
            if (!waits[order[b]->id]) continue;
            waits[order[b]->id] = false;
            run_block(&p, order[b]);
            if (!leave(&p, order[b])) continue;
            for (uint32_t n = 0; n < order[b]->last->at.succ_count; n++) {
                waits[order[b]->last->at.succs[n].block->id] = true;
                changed = true;
            }
        }
    }
    p.report = true;
    for (uint32_t b = 0; b < count; b++) {
        run_block(&p, order[b]);
        for (uint32_t n = 0; n < order[b]->last->at.succ_count; n++)
            for (uint32_t a = 0; a < order[b]->last->at.succs[n].block->params.count; a++) (void)along(&p, order[b]->last, n, a);
    }
    return !p.bad;
}
