/*
 * em_task_wait.c: what waits for another task: async let, continuations, the runtime functions behind Task.value and the
 * next() of a group; also the groups themselves, since they live in the async context like the others.
 *
 * Each of them needs storage that the runtime knows by its address while the function is suspended, so it lies in the
 * async context, which stays where it is. A place in the code that is reached again uses the same storage again: the
 * child task, continuation or group from before is gone by then.
 *
 *   async let      the record of the child, then the record of a wait for it. The token is the address of the first
 *   group          its value is its address
 *   continuation   a context of its own, whose parent is ours. The value is the task, which knows the context until it
 *                  goes on
 *
 * The runtime comes back with our own context, and with the error in x20 where the function can throw; after a continuation
 * with the context of that, and the error is in there.
 */
#include "em_builtin.h"
#include "em_value.h"

enum { LET_BYTES = 640, WAIT_BYTES = 40, GROUP_BYTES = 256, STORAGE_ALIGN = 16 };
enum {                                             /* the context of a continuation */
    CC_PARENT = 0, CC_RESUME = 8, CC_ERROR = 32, CC_RESULT = 40, CC_EXECUTOR = 48, CC_BYTES = 64,
    TASK_RESUME_CONTEXT = 64
};

static bool refuse(EmFn *e, OneWhy why, const IrInst *i, const char *text) {
    return em_refuse(e, why, ONE_CAP_STRUCTURED, i, "%s", text);
}

static bool begin(EmFn *e, const IrInst *i) {
    if (e->frame != EM_ASYNC) return refuse(e, ONE_WHY_UNSUPPORTED, i, "storage for a child task outside of an async function");
    return one_use(e->cx, ONE_EMIT, ONE_CAP_STRUCTURED, i->loc);
}

static EmMem storage(EmFn *e, uint32_t size) {
    AfFunc *f = em_async_frame(e);
    const AfMem at = f ? af_slot(f, size, STORAGE_ALIGN) : (AfMem){22, 0};
    return (EmMem){at.base, at.off};
}

static bool metadata(EmFn *e, int reg, const Ty *type) {
    return em_generic_argument(e, reg, &(AbiArg){.kind = ABI_ARG_METADATA, .type = type});
}

static const Ty *type_argument(const IrInst *i) {
    const Substs *subs = i->at.subs;
    return subs && subs->sig && subs->sig->param_count == 1 ? subs->types[0] : NULL;
}

/* To the block for the error in `reg`, which that block gets as its parameter. */
static bool error_edge(EmFn *e, const IrInst *i, uint32_t index, int reg) {
    const IrSucc *s = &i->at.succs[index];
    const IrBlock *to = s->block;
    if (!to || s->count || to->params.count != 1 || to->params.items[0]->is_addr || ev_size(e, to->params.items[0]) != 8)
        return refuse(e, ONE_WHY_BUG, i, "a block for an error without a place for it");
    em_put(e, reg, to->params.items[0]);
    return em_edge(e, i, index);
}

/* ---- async let ---- */

bool em_op_begin_async_let(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    const IrValue *closure = i->operands[0], *buffer = i->operands[1], *token = i->results[0];
    const IrSig *sig = ty_is(closure->ty, TY_LFUNC) ? closure->ty->as.lfunc : NULL;
    const Ty *type = type_argument(i);
    if (!type || !buffer->is_addr) return refuse(e, ONE_WHY_BUG, i, "an async let without type or buffer");
    if (!sig || closure->is_addr || !sig->async || sig->rep != IR_REP_THICK || sig->param_count || !sig->error ||
        ir_conv_is_addr(sig->error->conv) || sig->result_count != 1 || !ir_conv_is_addr(sig->results[0].conv) ||
        ev_size(e, closure) != 16)
        return refuse(e, ONE_WHY_UNKNOWN, i, "an async let with a function of another form");
    if (e->homes[token->id].kind != EM_HOME_NONE && ev_size(e, token) != 8)
        return refuse(e, ONE_WHY_BUG, i, "a token of another size");
    const EmMem let = storage(e, LET_BYTES + WAIT_BYTES);
    if (!metadata(e, 2, type)) return false;
    em_lea(e, 0, let);
    if (e->homes[token->id].kind != EM_HOME_NONE) em_store(e, 0, em_home(e, token), 8);
    em_const(e, 1, 0);                                         /* no options */
    em_load(e, 3, em_home(e, closure), 8);
    em_load(e, 4, em_at(em_home(e, closure), 8), 8);
    em_get_addr(e, 5, buffer);
    em_runtime(e, "swift_asyncLet_begin");
    return em_ok(e);
}

static bool wait_for_let(EmFn *e, const IrInst *i, const char *function) {
    if (!begin(e, i)) return false;
    const IrInst *start = i->operands[0]->def;
    if (!start || start->op != IR_START_ASYNC_LET_OP) return refuse(e, ONE_WHY_BUG, i, "a token that no async let made");
    em_get(e, 0, i->operands[0]);
    em_get_addr(e, 1, start->operands[1]);
    em_lea(e, 3, (EmMem){0, LET_BYTES});
    return em_suspend(e, function, 2, -1, false);
}

bool em_op_get_async_let(EmFn *e, const IrInst *i) { return wait_for_let(e, i, "swift_asyncLet_get"); }
bool em_op_end_async_let(EmFn *e, const IrInst *i) { return wait_for_let(e, i, "swift_asyncLet_finish"); }

bool em_op_try_get_async_let(EmFn *e, const IrInst *i) {
    if (i->at.succ_count != 2) return refuse(e, ONE_WHY_BUG, i, "an async let that throws without a way for it");
    if (!wait_for_let(e, i, "swift_asyncLet_get_throwing")) return false;
    const int failed = em_label(e);
    em_jump_zero(e, 20, true, false, failed);
    if (!em_edge(e, i, 0)) return false;
    em_place(e, failed);
    return error_edge(e, i, 1, 20);
}

/* ---- Continuations: the side that waits ---- */

/* The address to go on at has to be in the context before anybody gets the continuation, long before the await. The
 * point of the n-th continuation of the function is the n-th that was made: nothing else makes any. 0: `get` comes later
 * in the order of writing than `until`. */
static AfResume number_of(const EmFn *e, const IrInst *get, const IrInst *until) {
    AfResume n = 0;
    for (uint32_t b = 0; b < e->f->blocks.count; b++) {
        for (const IrInst *i = e->f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_GET_CONTINUATION_OP) n++;
            if (i == get) return n;
            if (i == until) return 0;
        }
    }
    return 0;
}

bool em_op_get_async_continuation_addr(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    AfFunc *f = em_async_frame(e);
    const EmMem context = storage(e, CC_BYTES);
    const AfResume point = f ? af_resume_point(f) : -1;
    if (point != number_of(e, i, NULL)) return refuse(e, ONE_WHY_BUG, i, "a place to go on at that belongs to something else");
    em_store(e, 22, em_at(context, CC_PARENT), 8);
    af_resume_address(f, 9, point);
    em_store(e, 9, em_at(context, CC_RESUME), 8);
    em_get_addr(e, 9, i->operands[0]);
    em_store(e, 9, em_at(context, CC_RESULT), 8);
    em_store(e, 31, em_at(context, CC_ERROR), 8);
    em_store(e, 31, em_at(context, CC_EXECUTOR), 8);           /* the generic executor: a hop follows */
    em_store(e, 31, em_at(context, CC_EXECUTOR + 8), 8);
    em_lea(e, 0, context);
    em_const(e, 1, i->at.flags & IR_F_THROWS ? 1 : 0);
    em_runtime(e, "swift_continuation_init");
    if (e->homes[i->results[0]->id].kind == EM_HOME_NONE) return em_ok(e);
    if (ev_size(e, i->results[0]) != 8) return refuse(e, ONE_WHY_BUG, i, "a continuation of another size");
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

bool em_op_await_async_continuation(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    const IrInst *get = i->operands[0]->def;
    const bool throws = i->at.flags & IR_F_THROWS;
    if (!get || get->op != IR_GET_CONTINUATION_OP || throws != ((get->at.flags & IR_F_THROWS) != 0) ||
        i->at.succ_count != (throws ? 2 : 1))
        return refuse(e, ONE_WHY_BUG, i, "a wait for something that is no continuation of this kind");
    const AfResume point = number_of(e, get, i);
    if (point < 1) return refuse(e, ONE_WHY_UNSUPPORTED, i, "a continuation that is awaited in a block in front of its own");
    AfFunc *f = em_async_frame(e);
    const EmMem context = storage(e, 8);
    em_get(e, 9, i->operands[0]);
    em_load(e, 0, (EmMem){9, TASK_RESUME_CONTEXT}, 8);
    em_store(e, 0, context, 8);
    if (!f || !em_ok(e)) return false;
    af_suspend(f, &(AfSuspend){.symbol = "_swift_continuation_await", .resume_reg = -1, .context_reg = -1,
                               .resumes_callee = true, .at = point});
    if (e->em->debug) em_debug_loc(e, i->loc);
    if (!throws) return em_edge(e, i, 0);
    const int failed = em_label(e);
    em_load(e, 9, context, 8);
    em_load(e, 10, (EmMem){9, CC_ERROR}, 8);
    em_jump_zero(e, 10, true, false, failed);
    if (!em_edge(e, i, 0)) return false;
    em_place(e, failed);
    return error_edge(e, i, 1, 10);
}

/* ---- Groups ---- */

/* The type of the children comes as type argument only. */
static bool create_group(EmFn *e, const IrInst *i, bool has_flags) {
    if (!begin(e, i)) return false;
    const Ty *type = type_argument(i);
    if (!type) return refuse(e, ONE_WHY_BUG, i, "a group without the type of its children");
    if (i->result_count != 1 || ev_size(e, i->results[0]) != 8 || (has_flags && ev_size(e, i->operands[0]) != 8))
        return refuse(e, ONE_WHY_UNKNOWN, i, "a group made from other operands");
    const EmMem group = storage(e, GROUP_BYTES);
    const int first = has_flags ? 1 : 0;
    if (!metadata(e, first + 1, type)) return false;
    if (has_flags) em_get(e, 0, i->operands[0]);
    em_lea(e, first, group);
    em_store(e, first, em_home(e, i->results[0]), 8);
    em_runtime(e, has_flags ? "swift_taskGroup_initializeWithFlags" : "swift_taskGroup_initialize");
    return em_ok(e);
}

bool em_builtin_CREATE_GROUP(EmFn *e, const IrInst *i) { return create_group(e, i, false); }
bool em_builtin_CREATE_GROUP_F(EmFn *e, const IrInst *i) { return create_group(e, i, true); }

bool em_builtin_DESTROY_GROUP(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    if (ev_size(e, i->operands[0]) != 8) return refuse(e, ONE_WHY_BUG, i, "a group of another size");
    em_get(e, 0, i->operands[0]);
    em_runtime(e, "swift_taskGroup_destroy");
    return em_ok(e);
}

/* ---- Functions of the runtime that the interface of the library declares as async ----
 * They have no record like an async function of Swift, and take the address to go on at and a record for the wait as two
 * more arguments. */

static const struct { const char *name; uint32_t args; bool throws; } waits[] = {
    {"swift_task_future_wait", 2, false}, {"swift_task_future_wait_throwing", 2, true},
    {"swift_taskGroup_wait_next_throwing", 2, true}, {"swift_taskGroup_waitAll", 3, true},
};

static const IrFunc *runtime_function(const IrInst *i) {
    const IrInst *ref = i->operand_count ? i->operands[0]->def : NULL;
    const IrFunc *f = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    return f && f->is_declaration && f->sig->async && f->symbol && !strncmp(f->symbol, "swift_", 6) ? f : NULL;
}

bool em_waits_in_runtime(const IrInst *i) { return runtime_function(i) != NULL; }

bool em_runtime_wait(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    const char *name = runtime_function(i)->symbol;
    uint32_t w = 0;
    const uint32_t count = sizeof(waits) / sizeof(waits[0]);
    while (w < count && strcmp(waits[w].name, name)) w++;
    if (w == count) return refuse(e, ONE_WHY_UNKNOWN, i, "an async function of the runtime whose arguments are not measured");
    const bool attempt = i->op == IR_TRY_APPLY_OP;
    if (ir_own_operands(i) != waits[w].args + 1 || i->result_count || !i->operands[1]->is_addr ||
        (attempt && (!waits[w].throws || i->at.succ_count != 2)) ||
        (!attempt && waits[w].throws && !(i->at.flags & IR_F_NOTHROW)))
        return refuse(e, ONE_WHY_BUG, i, "a wait in the runtime with other operands");
    for (uint32_t a = 1; a < waits[w].args; a++)
        if (i->operands[a + 1]->is_addr || ev_size(e, i->operands[a + 1]) != 8)
            return refuse(e, ONE_WHY_BUG, i, "a wait in the runtime with other operands");
    const EmMem record = storage(e, WAIT_BYTES);
    em_get_addr(e, 0, i->operands[1]);
    for (uint32_t a = 1; a < waits[w].args; a++) em_get(e, (int)a, i->operands[a + 1]);
    const int resume = (int)waits[w].args;
    em_lea(e, resume + 1, record);
    if (!em_suspend(e, name, resume, -1, false)) return false;
    if (!attempt) return em_ok(e);
    const int failed = em_label(e);
    em_jump_zero(e, 20, true, false, failed);
    if (!em_edge(e, i, 0)) return false;
    em_place(e, failed);
    return error_edge(e, i, 1, 20);
}
