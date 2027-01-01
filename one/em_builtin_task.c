/*
 * em_builtin_task.c: the Builtin functions of the concurrency library that do not suspend: making tasks, giving a
 * continuation its result, values and handlers of the running task, references to executors.
 *
 * All of it is measured on what the stock compiler emits. A task is made by
 *
 *   swift_task_create(flags, options, metadata of the result, function, context of the closure) -> (task, its context)
 *
 * which takes over the closure. The options are records on the stack, linked from the last one to the first, each
 * {kind, next, what it is about}. An option that was not given is nil, which for a pointer and for an executor is a
 * first word of zero, and has no record. For an owned executor that is nil the stock compiler passes a record of zeros
 * where we pass none; the runtime makes the same task of both.
 *
 * The result of a continuation goes where the context says that waits: the task has the context, the context the address.
 */
#include "em_builtin.h"
#include "em_value.h"

enum {
    TASK_RESUME_CONTEXT = 64,        /* of a task: the context it goes on with */
    CONTINUATION_RESULT = 40         /* of the context of a continuation: the address for the result */
};
enum { OPTION_SERIAL = 0, OPTION_GROUP = 1, OPTION_EXECUTOR = 5, OPTION_OWNED_EXECUTOR = 6, OPTION_NAME = 7 };
enum { SP = 31 };

static bool unknown(EmFn *e, const IrInst *i, const char *text) {
    return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_ASYNC, i, "%s", text);
}

static bool begin(EmFn *e, const IrInst *i) { return one_use(e->cx, ONE_EMIT, ONE_CAP_ASYNC, i->loc); }

static bool is_value(EmFn *e, const IrValue *v, uint32_t size) { return !v->is_addr && ev_size(e, v) == size; }

static EmMem word_of(EmFn *e, const IrValue *v, uint32_t n) { return em_at(em_home(e, v), 8 * n); }

/* reg = the metadata of T, the type argument of the call. May call. */
static bool result_metadata(EmFn *e, const IrInst *i, int reg) {
    const Substs *subs = i->at.subs;
    if (!subs || !subs->sig || subs->sig->param_count != 1 || !subs->types[0])
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_ASYNC, i, "a Builtin function without its type argument");
    return em_generic_argument(e, reg, &(AbiArg){.kind = ABI_ARG_METADATA, .type = subs->types[0]});
}

/* One word, or nothing if the function gives no result that is used. */
static bool give(EmFn *e, const IrInst *i, uint32_t words) {
    if (i->result_count != 1 || !is_value(e, i->results[0], 8 * words)) return unknown(e, i, "a result of another size");
    for (uint32_t n = 0; n < words; n++) em_store(e, (int)n, word_of(e, i->results[0], n), 8);
    return em_ok(e);
}

/* ---- Tasks ---- */

/* The runtime calls what is in the closure as `() async throws -> T` with the result in memory, and looks at the error
 * when it comes back. One that cannot throw leaves no answer there: only good if it never comes back. */
static bool never_returns(const IrValue *closure) {
    const IrInst *thick = closure->def;
    const IrInst *ref = thick && thick->op == IR_THIN_TO_THICK_OP ? thick->operands[0]->def : NULL;
    const IrFunc *f = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!f || f->is_declaration || !f->blocks.count) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        if (!f->blocks.items[b]->last || f->blocks.items[b]->last->op != IR_UNREACHABLE_OP) return false;
    return true;
}

static bool is_any_error(EmFn *e, const IrSlotTy *error) {
    return !ir_conv_is_addr(error->conv) && ty_is(error->ty, TY_EXIST) && error->ty->as.exist.proto_count == 1 &&
           dcl_is_known(e->cx, error->ty->as.exist.protos[0], DCL_K_ERROR);
}

static bool fits_task(EmFn *e, const IrInst *i, const IrValue *closure, bool has_result) {
    const IrSig *sig = ty_is(closure->ty, TY_LFUNC) ? closure->ty->as.lfunc : NULL;
    if (!sig || !is_value(e, closure, 16) || !sig->async || sig->rep != IR_REP_THICK || sig->noescape || sig->param_count)
        return unknown(e, i, "a task for something that is not an escaping async closure without parameters");
    if (sig->result_count != (has_result ? 1 : 0) || (has_result && !ir_conv_is_addr(sig->results[0].conv)))
        return unknown(e, i, "a task for a closure that does not put its result into memory");
    if (sig->error ? !is_any_error(e, sig->error) : !never_returns(closure))
        return unknown(e, i, "a task for a closure that does not throw any Error");
    return true;
}

static bool create_task(EmFn *e, const IrInst *i) {
    static const struct { uint8_t operand, kind, words; } options[] = {
        {1, OPTION_SERIAL, 2}, {2, OPTION_GROUP, 1}, {3, OPTION_EXECUTOR, 2}, {4, OPTION_OWNED_EXECUTOR, 2}, {5, OPTION_NAME, 1},
    };
    enum { COUNT = sizeof(options) / sizeof(options[0]), RECORD = 32, BLOCK = COUNT * RECORD + 16, METADATA = COUNT * RECORD };
    if (!begin(e, i)) return false;
    if (i->operand_count != 7 || !is_value(e, i->operands[0], 8)) return unknown(e, i, "a task made from other operands");
    for (uint32_t n = 0; n < COUNT; n++)
        if (!is_value(e, i->operands[options[n].operand], 8u * options[n].words))
            return unknown(e, i, "an option for a task in a form that was not measured");
    const IrValue *closure = i->operands[6];
    const Substs *subs = i->at.subs;
    const Ty *result = subs && subs->sig && subs->sig->param_count == 1 ? subs->types[0] : NULL;
    const bool empty = !result || ty_is_void(result);
    if (subs && !result) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_ASYNC, i, "a task with other type arguments than expected");
    /* () in memory takes no bytes: a closure for it may have the result or not. */
    const IrSig *sig = ty_is(closure->ty, TY_LFUNC) ? closure->ty->as.lfunc : NULL;
    if (!fits_task(e, i, closure, !empty || (sig && sig->result_count))) return false;

    em_adjust_sp(e, BLOCK, true);
    if (empty) {
        em_symbol(e, 2, "$sytN", false);
        em_lea(e, 2, (EmMem){2, 8});
    } else if (!result_metadata(e, i, 2)) return false;
    em_const(e, 1, 0);                                         /* the chain so far */
    for (uint32_t n = 0; n < COUNT; n++) {
        const IrValue *from = i->operands[options[n].operand];
        const EmMem record = {SP, n * RECORD};
        const int none = em_label(e);
        em_load(e, 9, word_of(e, from, 0), 8);
        em_jump_zero(e, 9, true, true, none);
        em_store(e, 9, em_at(record, 16), 8);
        if (options[n].words == 2) {
            em_load(e, 9, word_of(e, from, 1), 8);
            em_store(e, 9, em_at(record, 24), 8);
        }
        em_const(e, 9, options[n].kind);
        em_store(e, 9, record, 8);
        em_store(e, 1, em_at(record, 8), 8);
        em_lea(e, 1, record);
        em_place(e, none);
    }
    em_get(e, 0, i->operands[0]);
    em_load(e, 3, word_of(e, closure, 0), 8);
    em_load(e, 4, word_of(e, closure, 1), 8);
    em_runtime(e, "swift_task_create");
    em_adjust_sp(e, BLOCK, false);
    return give(e, i, 2);
}

bool em_builtin_CREATE_TASK(EmFn *e, const IrInst *i) { return create_task(e, i); }
bool em_builtin_CREATE_DISCARDING(EmFn *e, const IrInst *i) { return create_task(e, i); }

/* ---- Continuations: the side that has the result ---- */

static bool resume(EmFn *e, const IrInst *i, const char *function) {
    if (!begin(e, i)) return false;
    const IrValue *task = i->operands[0], *from = i->operands[1];
    if (!is_value(e, task, 8) || !from->is_addr) return bi_wrong(&(Bi){.e = e, .i = i});
    const TlInfo *info = ev_info(e, from->ty);
    if (!info) return false;
    const bool bits = info->fixed && info->takable;
    if (!bits && !result_metadata(e, i, 2)) return false;
    em_get(e, 9, task);
    em_load(e, 9, (EmMem){9, TASK_RESUME_CONTEXT}, 8);
    em_load(e, 0, (EmMem){9, CONTINUATION_RESULT}, 8);
    em_get_addr(e, 1, from);
    if (bits) em_copy_bytes(e, (EmMem){0, 0}, (EmMem){1, 0}, info->size);
    else ev_call_witness(e, 2, EV_VW_TAKE);
    em_get(e, 0, task);
    em_runtime(e, function);
    return em_ok(e);
}

bool em_builtin_RESUME_VALUE(EmFn *e, const IrInst *i) { return resume(e, i, "swift_continuation_resume"); }
bool em_builtin_RESUME_THROWING(EmFn *e, const IrInst *i) { return resume(e, i, "swift_continuation_throwingResume"); }

bool em_builtin_RESUME_ERROR(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    if (!is_value(e, i->operands[0], 8) || !is_value(e, i->operands[1], 8)) return bi_wrong(&(Bi){.e = e, .i = i});
    em_get(e, 0, i->operands[0]);
    em_get(e, 1, i->operands[1]);
    em_runtime(e, "swift_continuation_throwingResumeWithError");
    return em_ok(e);
}

/* ---- What belongs to the running task. Each `add` has its `remove` in the same function, last in, first out. ---- */

/* The token that `add` gives is only for the compiler: the runtime takes away what was pushed last. */
bool em_builtin_PUSH_LOCAL(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    if (!is_value(e, i->operands[0], 8) || !i->operands[1]->is_addr) return bi_wrong(&(Bi){.e = e, .i = i});
    if (!result_metadata(e, i, 2)) return false;
    em_get(e, 0, i->operands[0]);
    em_get_addr(e, 1, i->operands[1]);
    em_runtime(e, "swift_task_localValuePush");
    if (i->result_count != 1) return bi_wrong(&(Bi){.e = e, .i = i});
    if (ev_size(e, i->results[0]) == 8) em_store(e, 31, em_home(e, i->results[0]), 8);
    else if (ev_size(e, i->results[0])) return unknown(e, i, "a result of another size");
    return em_ok(e);
}

bool em_builtin_POP_LOCAL(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    em_runtime(e, "swift_task_localValuePop");
    return em_ok(e);
}

/* The closure is lent until `remove`: its code and context as two arguments. */
static bool add_handler(EmFn *e, const IrInst *i, const char *function) {
    if (!begin(e, i)) return false;
    const IrValue *closure = i->operands[0];
    const IrSig *sig = ty_is(closure->ty, TY_LFUNC) ? closure->ty->as.lfunc : NULL;
    if (!sig || sig->rep != IR_REP_THICK || sig->async || sig->error || sig->result_count || !is_value(e, closure, 16))
        return unknown(e, i, "a handler that is no plain closure");
    em_load(e, 0, word_of(e, closure, 0), 8);
    em_load(e, 1, word_of(e, closure, 1), 8);
    em_runtime(e, function);
    return give(e, i, 1);
}

static bool remove_handler(EmFn *e, const IrInst *i, const char *function) {
    if (!begin(e, i)) return false;
    if (!is_value(e, i->operands[0], 8)) return bi_wrong(&(Bi){.e = e, .i = i});
    em_get(e, 0, i->operands[0]);
    em_runtime(e, function);
    return em_ok(e);
}

bool em_builtin_ADD_CANCEL(EmFn *e, const IrInst *i) { return add_handler(e, i, "swift_task_addCancellationHandler"); }
bool em_builtin_REMOVE_CANCEL(EmFn *e, const IrInst *i) {
    return remove_handler(e, i, "swift_task_removeCancellationHandler");
}
bool em_builtin_ADD_ESCALATION(EmFn *e, const IrInst *i) {
    return add_handler(e, i, "swift_task_addPriorityEscalationHandler");
}
bool em_builtin_REMOVE_ESCALATION(EmFn *e, const IrInst *i) {
    return remove_handler(e, i, "swift_task_removePriorityEscalationHandler");
}

bool em_builtin_PUSH_SHIELD(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    const Bi b = bi_open(e, i);
    BiType bit;
    if (!bi_result(&b, 0, &bit)) return false;
    if (bit.bits != 1 || bit.lanes != 1 || bit.fp) return bi_wrong(&b);
    em_runtime(e, "swift_task_cancellationShieldPush");
    bi_set(&b, 0, bit, 0, 0);
    return bi_done(&b);
}

bool em_builtin_POP_SHIELD(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    em_runtime(e, "swift_task_cancellationShieldPop");
    return em_ok(e);
}

/* ---- Executors: an object, then its witness table. Bit 0 there: equal ones may be different objects. A table of zero:
 * the object is a default actor. ---- */

bool em_builtin_MAIN_EXECUTOR(EmFn *e, const IrInst *i) {
    if (!begin(e, i)) return false;
    em_runtime(e, "swift_task_getMainExecutor");
    return give(e, i, 2);
}

static bool executor(EmFn *e, const IrInst *i, const char *protocol, bool compares) {
    if (!begin(e, i)) return false;
    const IrValue *object = i->operands[0];
    if (!is_value(e, object, 8)) return unknown(e, i, "an executor that is not one reference");
    if (protocol) {
        /* The call has the type as argument, not how it conforms. */
        const Dcl *proto = dcl_find_type(e->cx, "_Concurrency", protocol);
        const Conf *conf = NULL;
        if (!proto || ty_conforms(e->cx, object->ty, proto, e->f->generics, &conf) != TY_YES || !conf)
            return unknown(e, i, "an executor whose conformance is not known");
        if (!em_generic_argument(e, 1, &(AbiArg){.kind = ABI_ARG_WITNESS, .type = object->ty, .conf = conf})) return false;
        if (compares) em_word(e, 0xb2400021u);                 /* orr x1, x1, #1 */
    } else em_const(e, 1, 0);
    em_get(e, 0, object);
    return give(e, i, 2);
}

bool em_builtin_DEFAULT_EXECUTOR(EmFn *e, const IrInst *i) { return executor(e, i, NULL, false); }
bool em_builtin_ORDINARY_EXECUTOR(EmFn *e, const IrInst *i) { return executor(e, i, "SerialExecutor", false); }
bool em_builtin_COMPLEX_EXECUTOR(EmFn *e, const IrInst *i) { return executor(e, i, "SerialExecutor", true); }
bool em_builtin_TASK_EXECUTOR(EmFn *e, const IrInst *i) { return executor(e, i, "TaskExecutor", false); }
