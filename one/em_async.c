/*
 * em_async.c: async functions and the calls of them.
 *
 * The function is split at every suspension by compiler/async_frame.c, which also writes the record that callers use.
 * Here everything of the plan, scratch included, is one slot of the async context. So a home stays where it is while the
 * function is suspended, and no address made from the stack pointer is ever kept. At sp are only the arguments of
 * synchronous calls. A block starts with no register in use, wherever it was reached from.
 */
#include "dbg.h"
#include "em_internal.h"
#include "abi_internal.h"

static const char *object_name(const EmFn *e, const char *symbol, const char *suffix) {
    return one_printf(e->cx->scratch, "_%s%s", symbol, suffix);
}

static bool wrong(EmFn *e, OneWhy why, const char *what) {
    return one_refuse(e->cx, ONE_EMIT, why, ONE_CAP_ASYNC, e->state->inst ? e->state->inst->loc : e->f->loc, "%s", what);
}

/* ---- For the other files ---- */

AfModule *em_async_module(EmModule *em) {
    if (!em->async) {
        em->async = ONE_NEW(em->cx->arena, AfModule);
        af_module_init(em->async, em->cg);
    }
    return em->async;
}

AfFunc *em_async_frame(EmFn *e) {
    if (e->frame == EM_ASYNC && e->state->async) return e->state->async;
    wrong(e, ONE_WHY_BUG, "suspension outside of an async function");
    return NULL;
}

AfMem em_async_mem(EmFn *e, EmMem m) {
    if (m.base == 22 && m.offset >= 0 && m.offset <= INT32_MAX) return (AfMem){22, (uint32_t)m.offset};
    wrong(e, ONE_WHY_BUG, "operand outside of the async context");
    return (AfMem){22, 0};
}

uint32_t em_async_piece(const EmFn *e) {
    const AfModule *m = e->frame == EM_ASYNC ? e->em->async : NULL;
    return m ? (uint32_t)(m->nentries + m->nreturns + m->ncontinuations) : 0;
}

static bool may_leave(EmFn *e) {
    return !e->state->held || wrong(e, ONE_WHY_BUG, "a register is held across a suspension");
}

/* The code behind a suspension belongs to the same line, but to another piece. */
static bool came_back(EmFn *e) {
    if (e->state->inst && e->em->debug) em_debug_loc(e, e->state->inst->loc);
    return em_ok(e);
}

bool em_suspend(EmFn *e, const char *function, int resume_reg, int context_reg, bool from_child) {
    AfFunc *f = em_async_frame(e);
    if (!f || !may_leave(e)) return false;
    af_suspend(f, &(AfSuspend){.symbol = object_name(e, function, ""), .resume_reg = resume_reg,
                               .context_reg = context_reg, .resumes_callee = from_child});
    return came_back(e);
}

bool em_hop(EmFn *e, EmMem executor) {
    AfFunc *f = em_async_frame(e);
    if (!f || !may_leave(e)) return false;
    af_hop(f, em_async_mem(e, executor));
    return came_back(e);
}

/* ---- Calls ---- */

static unsigned registers(const AbiResults *r, AbiWhere where) {
    unsigned most = 0;
    for (uint32_t i = 0; !r->indirect && i < r->piece_count; ++i) {
        if (r->spots[i].where != where || (where == ABI_X && r->spots[i].reg > 7)) continue;
        unsigned end = r->spots[i].reg + (r->pieces[i].cls == ABI_PAIR ? 2u : 1u);
        if (end > most) most = end;
    }
    return most;
}

static unsigned both(const AbiCall *abi, AbiWhere where) {
    unsigned a = registers(&abi->results, where), b = registers(&abi->error, where);
    return a > b ? a : b;
}

/* A thick value starts with the address of the record, like any other pointer to an async function. */
bool em_async_call_begin(EmFn *e, const IrInst *i, const AbiCall *abi, const IrFunc *direct, AfCall *call) {
    AfFunc *f = em_async_frame(e);
    if (!f || !may_leave(e)) return false;
    if (abi->stack_size) e->state->stack_args = em_scratch(e, abi->stack_size, 16);
    AfCallee callee = {.kind = AF_CALLEE_SYMBOL, .throws = abi->may_throw,
                       .results = AF_RESULTS(both(abi, ABI_X), both(abi, ABI_D))};
    if (direct) callee.symbol = object_name(e, direct->symbol, "Tu");
    else {
        callee.kind = AF_CALLEE_DESCRIPTOR;
        callee.mem = em_async_mem(e, em_home(e, i->operands[0]));
    }
    if (!em_ok(e)) return false;
    af_call_begin(f, call, callee);
    return em_ok(e);
}

bool em_async_call_end(EmFn *e, const AbiCall *abi, AfCall *call) {
    AfFunc *f = em_async_frame(e);
    if (!f) return false;
    if (abi->stack_size) {
        af_call_stack(f, call, 0, em_async_mem(e, e->state->stack_args), abi->stack_size);
        e->state->stack_args = (EmMem){0};
    }
    af_call_end(f, call);
    return came_back(e);
}

/* Results and error are in their registers. */
bool em_async_leave(EmFn *e, bool failure) {
    AfFunc *f = em_async_frame(e);
    if (!f) return false;
    if (failure) af_throw(f);
    else af_return(f);
    return em_ok(e);
}

/* ---- What was written where ---- */

static int by_place(const void *a, const void *b) {
    uint32_t x = ((const EmRange *)a)->start, y = ((const EmRange *)b)->start;
    return (x > y) - (x < y);
}

/* Every piece has a symbol of its own, made since `first`, but for the entry, which somebody may have named before. */
static bool code_ranges(EmFn *e, const char *entry, uint32_t start, size_t first) {
    const MeBuilder *me = e->em->me;
    int text = e->em->cg->secs.text;
    ONE_VEC(EmRange) pieces = {0};
    *ONE_PUSH(e->cx->scratch, &pieces) = (EmRange){.symbol = entry, .start = start};
    for (size_t n = first; n < me->nsyms; ++n) {
        const MeSym *s = &me->syms[n];
        if (s->sec_idx == text && !s->is_alt_entry && s->sec_off > start)
            *ONE_PUSH(e->cx->scratch, &pieces) = (EmRange){.symbol = s->name, .start = (uint32_t)s->sec_off, .resume = true};
    }
    qsort(pieces.items, pieces.count, sizeof(EmRange), by_place);
    for (uint32_t n = 0; n < pieces.count; ++n) {
        EmRange *r = &pieces.items[n];
        r->kind = EM_RANGE_CODE;
        r->section = text;
        r->says_saves = true;
        r->saves = em_saves(e->plan);
        r->end = n + 1 < pieces.count ? r[1].start : em_pc(e);
        if (!em_range(e->em, *r)) return false;
    }
    return true;
}

static bool data_range(EmModule *em, int section, uint32_t before, const char *symbol) {
    int n = me_find_sym(em->me, symbol);
    const MeSec *s = me_section(em->me, section);
    if (n < 0 || !s || em->me->syms[n].sec_idx != section || em->me->syms[n].sec_off < before) return false;
    uint32_t start = (uint32_t)em->me->syms[n].sec_off;
    if (start > before && !em_range(em, (EmRange){.kind = EM_RANGE_PAD, .section = section, .start = before, .end = start}))
        return false;
    return em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = section, .symbol = symbol, .start = start, .end = (uint32_t)s->len});
}

/* ---- Functions ---- */

/* An async function is two symbols: its code, and the record with the size of the frame that the code needs. Of weak symbols the
 * linker keeps one each and chooses for each alone. Another compiler has the same names with frames of another size, and our code
 * with its record would write behind the frame. So none of them is weak: what every object has for itself nobody else sees, and
 * what other files of the module call is there once and wins against all weak ones, code and record together. */
static AfLinkage linkage_of(IrLinkage linkage) {
    switch (linkage) {
    case IR_PUBLIC: return AF_PUBLIC;
    case IR_PUBLIC_NON_ABI: case IR_HIDDEN: return AF_PRIVATE_EXTERN;
    case IR_SHARED: default: return AF_LOCAL;
    }
}

static bool body(EmFn *e, EmPlan *plan, const char *name) {
    AfFunc *f = e->state->async;
    AfMem slot = af_slot(f, plan->frame_bytes - EM_CONTEXT_BYTES, 16);
    plan->origin = slot.off - EM_CONTEXT_BYTES;
    for (uint32_t n = 0; n < e->f->blocks.count; ++n) e->labels[e->f->blocks.items[n]->id] = em_label(e);
    uint32_t start = (uint32_t)e->em->me->syms[me_find_sym(e->em->me, name)].sec_off;
    size_t first = e->em->me->nsyms;
    if (!em_ok(e) || !em_prologue(e) || !em_blocks(e)) return false;
    e->state->inst = NULL;
    e->state->async = NULL;
    if (e->em->dbg) dbg_body(e);
    const MeSec *records = me_section(e->em->me, e->em->cg->secs.text_const);     /* the body has put its strings there */
    uint32_t before = records ? (uint32_t)records->len : 0;
    return af_end(f) && code_ranges(e, name, start, first) &&
           data_range(e->em, e->em->cg->secs.text_const, before, object_name(e, e->f->symbol, "Tu"));
}

bool em_async_function(EmModule *em, IrFunc *f) {
    OneCx *cx = em->cx;
    if (!one_use(cx, ONE_EMIT, ONE_CAP_ASYNC, f->loc)) return false;
    EmFnState state = {.mark = one_mark(cx)};
    EmPlan plan = {0};
    const char *why;
    EmFn e = {.em = em, .cx = cx, .f = f, .frame = EM_ASYNC, .state = &state, .plan = &plan,
              .abi = abi_entry_checked(cx, f, &why)};
    if (!e.abi) return wrong(&e, ONE_WHY_UNKNOWN, one_printf(cx->scratch, "unknown entry calling convention for %s", why));
    if (!em_plan(&e, &plan) || !em_ok(&e)) return false;
    const char *name = object_name(&e, f->symbol, "");
    int old = me_find_sym(em->me, name);
    if (old >= 0 && em->me->syms[old].sec_idx >= 0) return wrong(&e, ONE_WHY_BUG, "duplicate definition of an async function");
    AfModule *m = em_async_module(em);
    em->body_open = true;
    AfOptions options = {.symbol = name, .linkage = linkage_of(f->linkage), .throws = e.abi->may_throw,
                         .stack_bytes = plan.outgoing_bytes, .incoming_bytes = e.abi->stack_size,
                         .saved_registers = plan.saved[19] != 0};
    state.async = af_begin(m, &options);
    bool ok = state.async && body(&e, &plan, name);
    af_abandon(m->open);       /* after a refusal */
    em->body_open = false;
    return ok && one_clean_since(cx, state.mark) && me_ok(em->me);
}

/* ---- Module ---- */

bool em_async_finish(EmModule *em) {
    AfModule *m = em->async;
    if (!m) return true;
    static const char *const names[] = {"___swift_async_entry_functlets", "___swift_async_ret_functlets", "___swift_async_cont_functlets"};
    static const char *const sections[] = {"__swift_as_entry", "__swift_as_ret", "__swift_as_cont"};
    uint32_t before[3] = {0};
    for (int k = 0; k < 3; ++k) {
        int n = me_find_sym(em->me, names[k]);
        if (n >= 0 && em->me->syms[n].sec_idx >= 0) before[k] = (uint32_t)me_section(em->me, em->me->syms[n].sec_idx)->len;
    }
    af_module_finish(m);
    af_module_free(m);
    em->async = NULL;
    for (int s = 0; me_ok(em->me) && s < em->me->nsecs; ++s) {
        const MeSec *sec = &em->me->secs[s];
        for (int k = 0; k < 3; ++k)
            if (!strcmp(sec->sectname, sections[k]) && sec->len > before[k] &&
                !em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = s, .symbol = names[k], .start = before[k], .end = (uint32_t)sec->len}))
                return false;
    }
    return me_ok(em->me) || one_refuse(em->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_ASYNC, one_no_loc(),
                                       "cannot finish the async functions: %s", me_error(em->me));
}
