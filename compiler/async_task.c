#include "async_task.h"

/* Private helpers, defined by af_task_support when something refers to them. */
#define TK_BOX "_af_task_box"                /* heap metadata of a boxed closure */
#define TK_BOX_DESTROY "_af_task_box_destroy"
#define TK_NEVER "_af_task_never"            /* adapter for nonthrowing operations */
#define TK_ERROR_TYPE "_af_task_error_type"  /* accessor for any Error */
#define TK_ERROR_LIST "_af_task_error_list"
#define TK_CURRENT_COPY "_af_task_current_copy"

/* Value witness offsets. */
enum {
    TK_VW_DESTROY = 8,
    TK_VW_COPY = 16,
    TK_VW_GET_TAG = 48,
    TK_VW_PUT_TAG = 56,
    TK_VW_SIZE = 64
};

/* Bits of the flags word of swift_task_create. The low byte is the priority. */
enum {
    TK_COPY_LOCALS = 1 << 10,
    TK_INHERIT_CONTEXT = 1 << 11,
    TK_ENQUEUE = 1 << 12,
    TK_SYNCHRONOUS_START = 1 << 16
};

/* Kinds of task option records. */
enum { TK_OPTION_SERIAL = 0, TK_OPTION_OWNED_EXECUTOR = 6, TK_OPTION_NAME = 7 };

/* Layout of AfTaskInit.scratch. */
enum {
    TKS_FLAGS = 0,
    TKS_RESULT = 8,
    TKS_CODE = 16,
    TKS_CONTEXT = 24,
    TKS_NAME = 32,
    TKS_EXECUTOR = 40,
    TKS_HEAD = 56,          /* option list, then the task */
    TKS_SERIAL = 64,
    TKS_OWNED = 96,
    TKS_NAME_OPTION = 128,
    TKS_RUN = 152,
    TKS_SIZE = 160
};
_Static_assert(TKS_SIZE == AF_TASK_SCRATCH, "scratch layout");

static void tk_word(MeBuilder *m, int t, uint32_t word) { me_emit_u32(m, t, word); }
static void tk_mov(MeBuilder *m, int t, int to, int from) {
    if (to != from) tk_word(m, t, me_mov_x(to, from));
}
static void tk_call(MeBuilder *m, int t, const char *symbol) { me_emit_bl(m, t, symbol); }
static void tk_symbol(MeBuilder *m, int t, int reg, const char *symbol) {
    af_meta(m, t, reg, (AfMeta){.kind = AF_META_SYMBOL, .symbol = symbol});
}
static AfMeta tk_meta_at(AfMem mem) { return (AfMeta){.kind = AF_META_MEM, .mem = mem}; }
static size_t tk_here(MeBuilder *m, int t) { MeSec *s = me_section(m, t); return s ? s->len : 0; }

static bool tk_sync_mem(MeBuilder *m, AfMem mem) {
    if (!me_ok(m)) return false;
    if (mem.base == 19 || (mem.base >= 22 && mem.base <= 29) || mem.base == 31) return true;
    return me_fail(m, "task operand has a volatile base register");
}

static bool tk_slot_mem(AfFunc *f, AfMem mem) {
    if (!f || !me_ok(af_builder(f))) return false;
    return mem.base == 22 || me_fail(af_builder(f), "suspending task operand is not a context slot");
}

static bool tk_sync_meta(MeBuilder *m, AfMeta meta) {
    if (meta.kind == AF_META_MEM) return tk_sync_mem(m, meta.mem);
    return (meta.symbol && *meta.symbol) || me_fail(m, "task metadata without a symbol");
}

/* The address of a value: its memory, or the address stored there. */
static void tk_value(MeBuilder *m, int t, int reg, AfType type, AfMem mem) {
    if (type.abi) af_address(m, t, reg, mem);
    else af_load(m, t, reg, mem, 8);
}

/* Call a value witness of the metadata in x(meta). Uses x9. */
static void tk_witness(MeBuilder *m, int t, int meta, uint32_t offset) {
    tk_word(m, t, 0xf85f8000u | ((uint32_t)meta << 5) | 9); /* ldur x9, [meta, #-8] */
    tk_word(m, t, me_ldr_x_imm(9, 9, offset));
    tk_word(m, t, 0xd63f0120u); /* blr x9 */
}

/* Metadata that needs a call is resolved into a slot before a context or an
 * argument register is live. */
static AfMeta tk_settle(AfFunc *f, AfMeta meta) {
    MeBuilder *m = af_builder(f);
    if (meta.kind == AF_META_MEM && !tk_slot_mem(f, meta.mem)) return meta;
    if (meta.kind != AF_META_ACCESSOR) return meta;
    AfMem slot = af_slot(f, 8, 8);
    af_meta(m, af_text(f), 0, meta);
    af_store(m, af_text(f), 0, slot, 8);
    return tk_meta_at(slot);
}

static void tk_begin(AfFunc *f, AfCall *call, const char *descriptor, bool throws) {
    af_call_begin(f, call, (AfCallee){.kind = AF_CALLEE_SYMBOL, .symbol = descriptor,
                                      .throws = throws, .results = AF_RESULTS(0, 0)});
}

/* A borrowed async closure with an indirect result. extra holds an additional
 * argument. A thrown error goes to the error slot. */
static void tk_run(AfFunc *f, AfMem body, bool throws, AfType result, AfMem out,
                   const AfMem *extra, AfMem error) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfCall call;
    af_call_begin(f, &call, (AfCallee){.kind = AF_CALLEE_CLOSURE, .mem = body,
                                       .throws = throws, .results = AF_RESULTS(0, 0)});
    tk_value(m, t, 0, result, out);
    if (extra) af_load(m, t, 1, *extra, 8);
    af_call_end(f, &call);
    if (throws) af_store(m, t, 20, error, 8);
}

/* Task creation. */

static void tk_priority(MeBuilder *m, int t, const AfTaskInit *init, uint32_t flags) {
    AfMem slot = af_at(init->scratch, TKS_FLAGS);
    size_t none = 0;
    bool optional = init->priority == AF_PRIORITY_OPTIONAL;
    if (init->priority == AF_PRIORITY_RAW) flags |= init->priority_raw;
    me_emit_mov_imm64(m, t, 9, flags);
    af_store(m, t, 9, slot, 8);
    if (init->priority == AF_PRIORITY_NONE || init->priority == AF_PRIORITY_RAW) return;
    if (optional) {
        tk_mov(m, t, 0, 31);
        tk_call(m, t, "_$sScPMa");
        tk_mov(m, t, 2, 0);
        af_load(m, t, 0, init->priority_address, 8);
        tk_word(m, t, me_movz_w(1, 1));
        tk_witness(m, t, 2, TK_VW_GET_TAG);
        none = me_emit_cbnz_w_ph(m, t, 0);
    }
    af_load(m, t, 20, init->priority_address, 8);
    tk_call(m, t, "_$sScP8rawValues5UInt8Vvg");
    af_load(m, t, 9, slot, 8);
    tk_word(m, t, 0xb3401c09u); /* bfxil x9, x0, #0, #8 */
    af_store(m, t, 9, slot, 8);
    if (optional) me_patch_cb(m, t, none, tk_here(m, t));
}

/* The executor to start on. The closure or the caller keeps the actor alive. */
static void tk_isolation(MeBuilder *m, int t, const AfTaskInit *init) {
    AfMem pair = af_at(init->scratch, TKS_EXECUTOR);
    if (init->isolation_kind == AF_ISOLATION_EXECUTOR) {
        for (uint32_t i = 0; i < 16; i += 8) {
            af_load(m, t, 9, af_at(init->isolation, i), 8);
            af_store(m, t, 9, af_at(pair, i), 8);
        }
        return;
    }
    af_store(m, t, 31, pair, 8);
    af_store(m, t, 31, af_at(pair, 8), 8);
    if (init->isolation_kind == AF_ISOLATION_NONE) return;
    if (init->isolation_kind == AF_ISOLATION_CLOSURE) {
        /* The isolation is the first capture, after the 16-byte heap header. */
        af_load(m, t, 9, af_at(init->scratch, TKS_CONTEXT), 8);
        tk_word(m, t, me_ldr_x_imm(20, 9, 16));
        tk_word(m, t, me_ldr_x_imm(21, 9, 24));
    } else {
        af_load(m, t, 20, init->isolation, 8);
        af_load(m, t, 21, af_at(init->isolation, 8), 8);
    }
    size_t none = me_emit_cbz_x_ph(m, t, 20);
    tk_mov(m, t, 0, 20);
    tk_call(m, t, "_swift_getObjectType");
    tk_mov(m, t, 1, 21);
    tk_call(m, t, "_$sScA15unownedExecutorScevgTj");
    af_store(m, t, 0, pair, 8);
    af_store(m, t, 1, af_at(pair, 8), 8);
    me_patch_cb(m, t, none, tk_here(m, t));
}

/* Start an option record: kind, then the record created before it. The record
 * becomes the head of the list. */
static void tk_option(MeBuilder *m, int t, AfMem scratch, uint32_t at, uint16_t kind) {
    tk_word(m, t, me_movz_x(9, kind));
    af_store(m, t, 9, af_at(scratch, at), 8);
    af_load(m, t, 9, af_at(scratch, TKS_HEAD), 8);
    af_store(m, t, 9, af_at(scratch, at + 8), 8);
    af_address(m, t, 9, af_at(scratch, at));
    af_store(m, t, 9, af_at(scratch, TKS_HEAD), 8);
}

static bool tk_check_init(MeBuilder *m, const AfTaskInit *init, const AfMem *handle) {
    if (!init) return me_fail(m, "missing task description");
    if (init->scratch.off & 7) return me_fail(m, "misaligned task scratch memory");
    if ((unsigned)init->priority > AF_PRIORITY_OPTIONAL) return me_fail(m, "unknown task priority kind");
    if ((unsigned)init->isolation_kind > AF_ISOLATION_EXECUTOR) return me_fail(m, "unknown task isolation kind");
    return tk_sync_mem(m, init->scratch) && tk_sync_mem(m, init->operation) &&
           tk_sync_meta(m, init->result) && (!handle || tk_sync_mem(m, *handle)) &&
           (init->priority < AF_PRIORITY_VALUE || tk_sync_mem(m, init->priority_address)) &&
           (init->isolation_kind < AF_ISOLATION_ACTOR || tk_sync_mem(m, init->isolation)) &&
           (!init->has_name || tk_sync_mem(m, init->name)) &&
           (!init->has_executor || tk_sync_mem(m, init->executor));
}

void af_task_create(MeBuilder *m, int t, const AfTaskInit *init, const AfMem *handle) {
    if (!tk_check_init(m, init, handle)) return;
    AfMem s = init->scratch, pair = af_at(s, TKS_EXECUTOR);
    size_t skip;

    af_meta(m, t, 0, init->result);
    af_store(m, t, 0, af_at(s, TKS_RESULT), 8);
    for (uint32_t i = 0; i < 16; i += 8) {
        af_load(m, t, 9, af_at(init->operation, i), 8);
        af_store(m, t, 9, af_at(s, TKS_CODE + i), 8);
    }
    uint32_t flags = init->detached ? 0 : TK_COPY_LOCALS | TK_INHERIT_CONTEXT;
    flags |= init->immediate ? TK_SYNCHRONOUS_START : TK_ENQUEUE;
    tk_priority(m, t, init, flags);
    tk_isolation(m, t, init);

    /* An immediate task runs here if it is not isolated, or if this thread
     * already is on its executor. Otherwise it is enqueued like any other. */
    if (init->immediate) {
        af_load(m, t, 0, pair, 8);
        af_load(m, t, 1, af_at(pair, 8), 8);
        tk_word(m, t, me_movz_x(9, 1));
        size_t here = me_emit_cbz_x_ph(m, t, 0);
        tk_mov(m, t, 2, 31);
        tk_call(m, t, "_swift_task_isCurrentExecutorWithFlags");
        tk_word(m, t, 0x92400009u); /* and x9, x0, #1 */
        me_patch_cb(m, t, here, tk_here(m, t));
        af_store(m, t, 9, af_at(s, TKS_RUN), 8);
        skip = me_emit_cbnz_x_ph(m, t, 9);
        af_load(m, t, 10, af_at(s, TKS_FLAGS), 8);
        tk_word(m, t, 0xb274014au); /* orr x10, x10, #0x1000 */
        af_store(m, t, 10, af_at(s, TKS_FLAGS), 8);
        me_patch_cb(m, t, skip, tk_here(m, t));
    }

    /* The runtime wants an operation that reports errors in x20. A nonthrowing
     * one is boxed behind an adapter that reports none. */
    if (!init->throws) {
        me_emit_adr_sym(m, t, 0, TK_BOX);
        tk_word(m, t, me_add_imm(0, 0, 16));
        tk_word(m, t, me_movz_x(1, 32));
        tk_word(m, t, me_movz_x(2, 7));
        tk_call(m, t, "_swift_allocObject");
        for (uint32_t i = 0; i < 16; i += 8) {
            af_load(m, t, 9, af_at(s, TKS_CODE + i), 8);
            tk_word(m, t, me_str_x_imm(9, 0, 16 + i));
        }
        af_store(m, t, 0, af_at(s, TKS_CONTEXT), 8);
        me_emit_adr_sym(m, t, 9, TK_NEVER "Tu");
        af_store(m, t, 9, af_at(s, TKS_CODE), 8);
    }

    af_store(m, t, 31, af_at(s, TKS_HEAD), 8);
    if (init->isolation_kind != AF_ISOLATION_NONE) {
        af_load(m, t, 10, pair, 8);
        af_load(m, t, 11, af_at(pair, 8), 8);
        tk_word(m, t, 0xaa0b0149u); /* orr x9, x10, x11 */
        skip = me_emit_cbz_x_ph(m, t, 9);
        af_store(m, t, 10, af_at(s, TKS_SERIAL + 16), 8);
        af_store(m, t, 11, af_at(s, TKS_SERIAL + 24), 8);
        tk_option(m, t, s, TKS_SERIAL, TK_OPTION_SERIAL);
        me_patch_cb(m, t, skip, tk_here(m, t));
    }
    if (init->has_executor) {
        af_load(m, t, 0, init->executor, 8);
        skip = me_emit_cbz_x_ph(m, t, 0);
        af_store(m, t, 0, af_at(s, TKS_OWNED + 16), 8);
        tk_call(m, t, "_swift_unknownObjectRetain"); /* the task owns it */
        af_load(m, t, 9, af_at(init->executor, 8), 8);
        af_store(m, t, 9, af_at(s, TKS_OWNED + 24), 8);
        tk_option(m, t, s, TKS_OWNED, TK_OPTION_OWNED_EXECUTOR);
        me_patch_cb(m, t, skip, tk_here(m, t));
    }
    if (init->has_name) {
        /* The runtime copies the characters out of a temporary array. */
        af_store(m, t, 31, af_at(s, TKS_NAME), 8);
        af_load(m, t, 0, init->name, 8);
        af_load(m, t, 1, af_at(init->name, 8), 8);
        skip = me_emit_cbz_x_ph(m, t, 1);
        tk_call(m, t, "_$sSS11utf8CStrings15ContiguousArrayVys4Int8VGvg");
        af_store(m, t, 0, af_at(s, TKS_NAME), 8);
        tk_word(m, t, me_add_imm(9, 0, 32));
        af_store(m, t, 9, af_at(s, TKS_NAME_OPTION + 16), 8);
        tk_option(m, t, s, TKS_NAME_OPTION, TK_OPTION_NAME);
        me_patch_cb(m, t, skip, tk_here(m, t));
    }

    af_load(m, t, 0, af_at(s, TKS_FLAGS), 8);
    af_load(m, t, 1, af_at(s, TKS_HEAD), 8);
    af_load(m, t, 2, af_at(s, TKS_RESULT), 8);
    af_load(m, t, 3, af_at(s, TKS_CODE), 8);
    af_load(m, t, 4, af_at(s, TKS_CONTEXT), 8);
    tk_call(m, t, "_swift_task_create");
    af_store(m, t, 0, af_at(s, TKS_HEAD), 8);
    if (init->has_name) {
        af_load(m, t, 0, af_at(s, TKS_NAME), 8);
        tk_call(m, t, "_swift_release");
    }
    if (init->immediate) {
        af_load(m, t, 9, af_at(s, TKS_RUN), 8);
        skip = me_emit_cbz_x_ph(m, t, 9);
        af_load(m, t, 0, af_at(s, TKS_HEAD), 8);
        af_load(m, t, 1, pair, 8);
        af_load(m, t, 2, af_at(pair, 8), 8);
        tk_call(m, t, "_swift_task_immediate");
        me_patch_cb(m, t, skip, tk_here(m, t));
    }
    af_load(m, t, 0, af_at(s, TKS_HEAD), 8);
    if (handle) af_store(m, t, 0, *handle, 8);
    else tk_call(m, t, "_swift_release");
}

/* Task handles. */

void af_task_value(AfFunc *f, AfMem task, AfType result, bool throws, AfMem out) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!tk_slot_mem(f, task) || !tk_slot_mem(f, out)) return;
    if (throws) {
        /* The runtime links the 40-byte wait record into the task and resumes
         * our own context, with the error in x20. */
        AfMem record = af_slot(f, 40, 16);
        tk_value(m, t, 0, result, out);
        af_load(m, t, 1, task, 8);
        af_address(m, t, 3, record);
        af_suspend(f, &(AfSuspend){.symbol = "_swift_task_future_wait_throwing",
                                   .resume_reg = 2, .context_reg = -1, .at = -1});
        return;
    }
    AfMeta type = tk_settle(f, result.meta);
    AfCall call;
    tk_begin(f, &call, "_$sScTss5NeverORs_rlE5valuexvgTu", false);
    tk_value(m, t, 0, result, out);
    af_load(m, t, 1, task, 8);
    af_meta(m, t, 2, type);
    af_call_end(f, &call);
}

void af_task_result(AfFunc *f, AfMem task, AfMeta success, bool throws, AfType result, AfMem out) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!tk_slot_mem(f, task) || !tk_slot_mem(f, out)) return;
    AfMeta type = tk_settle(f, success);
    AfMeta failure = {.kind = AF_META_SYMBOL, .symbol = "_$ss5NeverON"};
    if (throws) {
        AfMem slot = af_slot(f, 8, 8);
        tk_call(m, t, TK_ERROR_TYPE);
        af_store(m, t, 0, slot, 8);
        failure = tk_meta_at(slot);
    }
    AfCall call;
    tk_begin(f, &call, "_$sScT6results6ResultOyxq_GvgTu", false);
    tk_value(m, t, 0, result, out);
    af_load(m, t, 1, task, 8);
    af_meta(m, t, 2, type);
    af_meta(m, t, 3, failure);
    tk_symbol(m, t, 4, throws ? "_$ss5ErrorWS" : "_$ss5NeverOs5ErrorsWP");
    af_call_end(f, &call);
}

void af_task_cancel(MeBuilder *m, int t, AfMem task) {
    if (!tk_sync_mem(m, task)) return;
    af_load(m, t, 0, task, 8);
    tk_call(m, t, "_swift_task_cancel");
}

/* A Bool result defines only its lowest bit. */
static void tk_bool(MeBuilder *m, int t) { tk_word(m, t, 0x12000000u); /* and w0, w0, #1 */ }

void af_task_is_cancelled(MeBuilder *m, int t, AfMem task, bool ignore_shield) {
    if (!tk_sync_mem(m, task)) return;
    af_load(m, t, 0, task, 8);
    if (ignore_shield) tk_word(m, t, me_movz_x(1, 1));
    tk_call(m, t, ignore_shield ? "_swift_task_isCancelledWithFlags" : "_swift_task_isCancelled");
    tk_bool(m, t);
}

void af_current_is_cancelled(MeBuilder *m, int t) {
    tk_call(m, t, "_$sScTss5NeverORszABRs_rlE11isCancelledSbvgZ");
    tk_bool(m, t);
}

void af_check_cancellation(MeBuilder *m, int t) {
    tk_mov(m, t, 21, 31);
    tk_call(m, t, "_$sScTss5NeverORszABRs_rlE17checkCancellationyyKFZ");
}

static void tk_get_priority(MeBuilder *m, int t, AfMem out, const char *getter) {
    if (!tk_sync_mem(m, out)) return;
    af_load(m, t, 8, out, 8);
    tk_call(m, t, getter);
}

void af_current_priority(MeBuilder *m, int t, AfMem out_address) {
    tk_get_priority(m, t, out_address, "_$sScTss5NeverORszABRs_rlE15currentPriorityScPvgZ");
}

void af_base_priority(MeBuilder *m, int t, AfMem out_address) {
    tk_get_priority(m, t, out_address, "_$sScTss5NeverORszABRs_rlE12basePriorityScPSgvgZ");
}

/* Suspending. */

void af_yield(AfFunc *f) {
    if (!f) return;
    AfCall call;
    tk_begin(f, &call, "_$sScTss5NeverORszABRs_rlE5yieldyyYaFZTu", false);
    af_call_end(f, &call);
}

void af_sleep_nanoseconds(AfFunc *f, AfMem nanoseconds, bool throws) {
    if (!tk_slot_mem(f, nanoseconds)) return;
    AfCall call;
    tk_begin(f, &call, throws ? "_$sScTss5NeverORszABRs_rlE5sleep11nanosecondsys6UInt64V_tYaKFZTu"
                              : "_$sScTss5NeverORszABRs_rlE5sleepyys6UInt64VYaFZTu", throws);
    af_load(af_builder(f), af_text(f), 0, nanoseconds, 8);
    af_call_end(f, &call);
}

/* Task-allocated storage for one value of the type whose metadata is in a slot.
 * Such buffers are freed in reverse order. */
static AfMem tk_buffer(AfFunc *f, AfMem meta) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem slot = af_slot(f, 8, 8);
    af_load(m, t, 9, meta, 8);
    tk_word(m, t, 0xf85f8129u); /* ldur x9, [x9, #-8] */
    tk_word(m, t, me_ldr_x_imm(9, 9, TK_VW_SIZE));
    tk_word(m, t, me_add_imm(9, 9, 15));
    tk_word(m, t, 0x927ced20u); /* and x0, x9, #-16 */
    tk_call(m, t, "_swift_task_alloc");
    af_store(m, t, 0, slot, 8);
    return slot;
}

static void tk_free(AfFunc *f, AfMem buffer) {
    af_load(af_builder(f), af_text(f), 0, buffer, 8);
    tk_call(af_builder(f), af_text(f), "_swift_task_dealloc");
}

static void tk_destroy(AfFunc *f, AfMem buffer, AfMem meta) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    af_load(m, t, 0, buffer, 8);
    af_load(m, t, 1, meta, 8);
    tk_witness(m, t, 1, TK_VW_DESTROY);
}

typedef struct {
    AfMem type, witness, address, error;
    AfMem tolerance;
    bool owns_clock, owns_tolerance;
} TkSleep;

/* Metadata of an associated type of the clock, stored in a new slot. */
static AfMem tk_associated(AfFunc *f, const TkSleep *s, const char *requirement) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem slot = af_slot(f, 8, 8);
    tk_mov(m, t, 0, 31);
    af_load(m, t, 1, s->witness, 8);
    af_load(m, t, 2, s->type, 8);
    tk_symbol(m, t, 3, "_$ss5ClockTL");
    tk_symbol(m, t, 4, requirement);
    tk_call(m, t, "_swift_getAssociatedTypeWitness");
    af_store(m, t, 0, slot, 8);
    return slot;
}

static bool tk_sleep_open(AfFunc *f, const AfClock *clock, const AfMem *tolerance, TkSleep *s) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if ((clock && (!tk_slot_mem(f, clock->address) || !tk_sync_meta(m, clock->type) ||
                   !tk_sync_meta(m, clock->witness))) || (tolerance && !tk_slot_mem(f, *tolerance)))
        return false;
    *s = (TkSleep){.type = af_slot(f, 8, 8), .witness = af_slot(f, 8, 8), .error = af_slot(f, 8, 8),
                   .owns_clock = !clock, .owns_tolerance = !tolerance};
    if (clock) {
        af_meta(m, t, 0, clock->type);
        af_store(m, t, 0, s->type, 8);
        af_meta(m, t, 0, clock->witness);
        af_store(m, t, 0, s->witness, 8);
        s->address = clock->address;
    } else {
        tk_mov(m, t, 0, 31);
        tk_call(m, t, "_$ss15ContinuousClockVMa");
        af_store(m, t, 0, s->type, 8);
        tk_mov(m, t, 1, 0);
        tk_symbol(m, t, 0, "_$ss15ContinuousClockVs0B0sMc");
        tk_mov(m, t, 2, 31);
        tk_call(m, t, "_swift_getWitnessTable");
        af_store(m, t, 0, s->witness, 8);
        s->address = tk_buffer(f, s->type);
        af_load(m, t, 8, s->address, 8);
        tk_call(m, t, "_$ss5ClockPss010ContinuousA0VRszrlE10continuousADvgZ");
    }
    if (tolerance) {
        s->tolerance = *tolerance;
        return true;
    }
    AfMem duration = tk_associated(f, s, "_$s8Durations5ClockPTl"), optional = af_slot(f, 8, 8);
    tk_mov(m, t, 1, 0);
    tk_mov(m, t, 0, 31);
    tk_call(m, t, "_$sSqMa");
    af_store(m, t, 0, optional, 8);
    s->tolerance = tk_buffer(f, optional);
    tk_word(m, t, me_movz_w(1, 1));
    tk_word(m, t, me_movz_w(2, 1));
    af_load(m, t, 3, duration, 8);
    tk_witness(m, t, 3, TK_VW_PUT_TAG);
    return true;
}

static void tk_sleep_close(AfFunc *f, const TkSleep *s) {
    if (s->owns_tolerance) tk_free(f, s->tolerance); /* nil needs no destruction */
    if (s->owns_clock) {
        tk_destroy(f, s->address, s->type);
        tk_free(f, s->address);
    }
    af_load(af_builder(f), af_text(f), 20, s->error, 8);
}

void af_sleep_until(AfFunc *f, const AfClock *clock, AfMem deadline_address, const AfMem *tolerance_address) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    TkSleep s;
    if (!tk_slot_mem(f, deadline_address) || !tk_sleep_open(f, clock, tolerance_address, &s)) return;
    AfCall call;
    tk_begin(f, &call, "_$sScTss5NeverORszABRs_rlE5sleep5until9tolerance5clocky"
                       "7InstantQyd___8DurationQyd__Sgqd__tYaKs5ClockRd__lFZTu", true);
    af_load(m, t, 0, deadline_address, 8);
    af_load(m, t, 1, s.tolerance, 8);
    af_load(m, t, 2, s.address, 8);
    af_load(m, t, 3, s.type, 8);
    af_load(m, t, 4, s.witness, 8);
    af_call_end(f, &call);
    af_store(m, t, 20, s.error, 8);
    tk_sleep_close(f, &s);
}

void af_sleep_for(AfFunc *f, const AfClock *clock, AfMem duration_address, const AfMem *tolerance_address) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    TkSleep s;
    if (!tk_slot_mem(f, duration_address) || !tk_sleep_open(f, clock, tolerance_address, &s)) return;

    /* deadline = clock.now.advanced(by: duration) */
    AfMem instant = tk_associated(f, &s, "_$s7Instants5ClockPTl");
    AfMem now = tk_buffer(f, instant), deadline = tk_buffer(f, instant);
    af_load(m, t, 8, now, 8);
    af_load(m, t, 20, s.address, 8);
    af_load(m, t, 0, s.type, 8);
    af_load(m, t, 1, s.witness, 8);
    tk_call(m, t, "_$ss5ClockP3now7InstantQzvgTj");
    af_load(m, t, 0, s.witness, 8);
    af_load(m, t, 1, s.type, 8);
    af_load(m, t, 2, instant, 8);
    tk_symbol(m, t, 3, "_$ss5ClockTL");
    tk_symbol(m, t, 4, "_$ss5ClockP7InstantAB_s0B8ProtocolTn");
    tk_call(m, t, "_swift_getAssociatedConformanceWitness");
    tk_mov(m, t, 2, 0);
    af_load(m, t, 1, instant, 8);
    af_load(m, t, 0, duration_address, 8);
    af_load(m, t, 8, deadline, 8);
    af_load(m, t, 20, now, 8);
    tk_call(m, t, "_$ss15InstantProtocolP8advanced2byx8DurationQz_tFTj");
    tk_destroy(f, now, instant);

    AfCall call;
    tk_begin(f, &call, "_$ss5ClockP5sleep5until9tolerancey7InstantQz_8DurationQzSgtYaKFTjTu", true);
    af_load(m, t, 0, deadline, 8);
    af_load(m, t, 1, s.tolerance, 8);
    af_load(m, t, 2, s.type, 8);
    af_load(m, t, 3, s.witness, 8);
    af_load(m, t, 20, s.address, 8);
    af_call_end(f, &call);
    af_store(m, t, 20, s.error, 8);
    tk_destroy(f, deadline, instant);
    tk_free(f, deadline);
    tk_free(f, now);
    tk_sleep_close(f, &s);
}

/* Cancellation handlers. */

void af_cancel_handler_push(MeBuilder *m, int t, AfMem handler, AfMem record) {
    if (!tk_sync_mem(m, handler) || !tk_sync_mem(m, record)) return;
    af_load(m, t, 0, handler, 8);
    af_load(m, t, 1, af_at(handler, 8), 8);
    tk_call(m, t, "_swift_task_addCancellationHandler");
    af_store(m, t, 0, record, 8);
}

void af_cancel_handler_pop(MeBuilder *m, int t, AfMem record) {
    if (!tk_sync_mem(m, record)) return;
    af_load(m, t, 0, record, 8);
    tk_call(m, t, "_swift_task_removeCancellationHandler");
}

void af_with_cancellation_handler(AfFunc *f, AfMem operation, bool throws, AfMem handler,
                                  AfType result, AfMem out) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!tk_slot_mem(f, operation) || !tk_slot_mem(f, handler) || !tk_slot_mem(f, out)) return;
    AfMem record = af_slot(f, 8, 8), error = af_slot(f, 8, 8);
    af_cancel_handler_push(m, t, handler, record);
    tk_run(f, operation, throws, result, out, NULL, error);
    af_cancel_handler_pop(m, t, record);
    if (throws) af_load(m, t, 20, error, 8);
}

/* Task-local values. */

void af_task_local_push(MeBuilder *m, int t, AfMem key, AfType type, AfMem value) {
    if (!tk_sync_mem(m, key) || !tk_sync_mem(m, value) || !tk_sync_meta(m, type.meta)) return;
    af_meta(m, t, 2, type.meta);
    tk_value(m, t, 1, type, value);
    af_load(m, t, 0, key, 8);
    tk_call(m, t, "_swift_task_localValuePush");
}

void af_task_local_pop(MeBuilder *m, int t) { tk_call(m, t, "_swift_task_localValuePop"); }

void af_task_local_get(MeBuilder *m, int t, AfMem key, AfType type, AfMem out) {
    if (!tk_sync_mem(m, key) || !tk_sync_mem(m, out) || !tk_sync_meta(m, type.meta)) return;
    af_load(m, t, 0, key, 8);
    tk_call(m, t, "_swift_task_localValueGet");
    tk_mov(m, t, 20, 0);
    size_t unbound = me_emit_cbz_x_ph(m, t, 0);
    af_meta(m, t, 2, type.meta);
    tk_mov(m, t, 1, 20);
    tk_value(m, t, 0, type, out);
    tk_witness(m, t, 2, TK_VW_COPY);
    size_t done = me_emit_b_ph(m, t);
    me_patch_cb(m, t, unbound, tk_here(m, t));
    af_load(m, t, 20, key, 8);
    tk_value(m, t, 8, type, out);
    tk_call(m, t, "_$ss9TaskLocalC3getxyF");
    me_patch_b(m, t, done, tk_here(m, t));
}

void af_task_local_with(AfFunc *f, AfMem key, AfType type, AfMem value, AfMem body, bool throws,
                        AfType result, AfMem out) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!tk_slot_mem(f, key) || !tk_slot_mem(f, value) || !tk_slot_mem(f, body) ||
        !tk_slot_mem(f, out)) return;
    AfMem error = af_slot(f, 8, 8);
    af_task_local_push(m, t, key, type, value);
    tk_run(f, body, throws, result, out, NULL, error);
    af_task_local_pop(m, t);
    if (throws) af_load(m, t, 20, error, 8);
}

void af_task_local_with_sync(MeBuilder *m, int t, AfMem key, AfType type, AfMem value, AfMem body,
                             bool throws, AfType result, AfMem out) {
    if (!tk_sync_mem(m, body) || !tk_sync_mem(m, out)) return;
    af_task_local_push(m, t, key, type, value);
    tk_value(m, t, 8, result, out);
    af_load(m, t, 9, body, 8);
    af_load(m, t, 20, af_at(body, 8), 8);
    if (throws) tk_mov(m, t, 21, 31);
    tk_word(m, t, 0xd63f0120u); /* blr x9 */
    af_task_local_pop(m, t);    /* keeps x21 */
}

/* The current task. */

void af_with_current_task_sync(MeBuilder *m, int t, AfMem body, bool throws, AfType result, AfMem out) {
    if (!tk_sync_mem(m, body) || !tk_sync_mem(m, out) || !tk_sync_meta(m, result.meta)) return;
    (void)throws; /* rethrows: the entry always has the error register */
    af_meta(m, t, 2, result.meta);
    tk_value(m, t, 8, result, out);
    af_load(m, t, 0, body, 8);
    af_load(m, t, 1, af_at(body, 8), 8);
    tk_mov(m, t, 21, 31);
    tk_call(m, t, "_$ss21withUnsafeCurrentTask4bodyxxSctSgKXE_tKlF");
}

/* Leave the metadata of UnsafeCurrentTask? in x0. */
static void tk_current_type(MeBuilder *m, int t) {
    tk_mov(m, t, 0, 31);
    tk_call(m, t, "_$sSctMa");
    tk_mov(m, t, 1, 0);
    tk_mov(m, t, 0, 31);
    tk_call(m, t, "_$sSqMa");
}

void af_current_task_begin(AfFunc *f, AfMem slot) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!tk_slot_mem(f, slot)) return;
    AfMem type = af_slot(f, 8, 8);
    tk_current_type(m, t);
    af_store(m, t, 0, type, 8);
    AfMem buffer = tk_buffer(f, type);
    af_load(m, t, 8, buffer, 8);
    af_store(m, t, 8, slot, 8);
    me_emit_adr_sym(m, t, 0, TK_CURRENT_COPY);
    tk_mov(m, t, 1, 31);
    af_load(m, t, 2, type, 8);
    tk_mov(m, t, 21, 31);
    tk_call(m, t, "_$ss21withUnsafeCurrentTask4bodyxxSctSgKXE_tKlF");
}

void af_current_task_end(AfFunc *f, AfMem slot) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!tk_slot_mem(f, slot)) return;
    tk_current_type(m, t);
    tk_mov(m, t, 1, 0);
    af_load(m, t, 0, slot, 8);
    tk_witness(m, t, 1, TK_VW_DESTROY);
    tk_free(f, slot);
}

void af_with_current_task(AfFunc *f, AfMem body, bool throws, AfType result, AfMem out) {
    if (!tk_slot_mem(f, body) || !tk_slot_mem(f, out)) return;
    AfMem current = af_slot(f, 8, 8), error = af_slot(f, 8, 8);
    af_current_task_begin(f, current);
    tk_run(f, body, throws, result, out, &current, error);
    af_current_task_end(f, current);
    if (throws) af_load(af_builder(f), af_text(f), 20, error, 8);
}

/* Private helpers. */

static bool tk_wanted(const MeBuilder *m, const char *symbol) {
    int index = me_find_sym(m, symbol);
    return index >= 0 && m->syms[index].sec_idx < 0;
}

static void tk_function(MeBuilder *m, int t, const char *symbol) {
    me_align(m, t, 2);
    me_def_here(m, symbol, t, false, false, false);
}

/* Call the boxed nonthrowing operation, then report success. */
static void tk_emit_never(AfModule *am) {
    AfFunc *f = af_begin(am, &(AfOptions){.symbol = TK_NEVER, .linkage = AF_LOCAL, .throws = true});
    if (!f) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem closure = af_slot(f, 16, 8), result = af_slot(f, 8, 8);
    af_store(m, t, 0, result, 8);
    tk_word(m, t, me_ldr_x_imm(9, 20, 16));
    tk_word(m, t, me_ldr_x_imm(10, 20, 24));
    af_store(m, t, 9, closure, 8);
    af_store(m, t, 10, af_at(closure, 8), 8);
    tk_run(f, closure, false, (AfType){0}, result, NULL, result);
    af_return(f);
    af_end(f);
}

static void tk_emit_box(MeBuilder *m, int t) {
    int data = me_sec(m, "__DATA", "__const", 3, S_REGULAR);
    me_align(m, data, 3);
    me_def_here(m, TK_BOX, data, false, false, false);
    me_emit_ptr(m, data, TK_BOX_DESTROY);
    me_emit_u64(m, data, 0);    /* no value witnesses */
    me_emit_u64(m, data, 1024); /* a local heap variable */
    me_emit_u64(m, data, 16);   /* offset of the first capture */
    me_emit_u64(m, data, 0);    /* no capture description */

    tk_function(m, t, TK_BOX_DESTROY); /* the box is in x20 */
    tk_word(m, t, 0xa9bf7bfdu); /* stp x29, x30, [sp, #-16]! */
    tk_word(m, t, me_add_imm(29, 31, 0));
    tk_word(m, t, me_ldr_x_imm(0, 20, 24));
    tk_call(m, t, "_swift_release");
    tk_mov(m, t, 0, 20);
    tk_word(m, t, me_movz_x(1, 32));
    tk_word(m, t, me_movz_x(2, 7));
    tk_word(m, t, 0xa8c17bfdu); /* ldp x29, x30, [sp], #16 */
    me_emit_b(m, t, "_swift_deallocObject");
}

static void tk_emit_error_type(MeBuilder *m, int t) {
    int data = me_sec(m, "__DATA", "__const", 3, S_REGULAR);
    me_align(m, data, 3);
    me_def_here(m, TK_ERROR_LIST, data, false, false, false);
    me_emit_ptr(m, data, "_$ss5ErrorMp");

    tk_function(m, t, TK_ERROR_TYPE);
    tk_word(m, t, me_movz_x(0, 1)); /* no class constraint */
    tk_word(m, t, me_movz_x(1, 0));
    tk_word(m, t, me_movz_x(2, 1));
    me_emit_adr_sym(m, t, 3, TK_ERROR_LIST);
    me_emit_b(m, t, "_swift_getExistentialTypeMetadata");
}

/* { $0 } for withUnsafeCurrentTask: copy the optional at x0 to x8. */
static void tk_emit_current_copy(MeBuilder *m, int t) {
    tk_function(m, t, TK_CURRENT_COPY);
    tk_word(m, t, 0xa9be7bfdu); /* stp x29, x30, [sp, #-32]! */
    tk_word(m, t, me_add_imm(29, 31, 0));
    tk_word(m, t, me_str_x_imm(0, 31, 16));
    tk_word(m, t, me_str_x_imm(8, 31, 24));
    tk_current_type(m, t);
    tk_mov(m, t, 2, 0);
    tk_word(m, t, me_ldr_x_imm(1, 31, 16));
    tk_word(m, t, me_ldr_x_imm(0, 31, 24));
    tk_witness(m, t, 2, TK_VW_COPY);
    tk_word(m, t, 0xa8c27bfdu); /* ldp x29, x30, [sp], #32 */
    tk_word(m, t, 0xd65f03c0u); /* ret */
}

void af_task_support(AfModule *am) {
    MeBuilder *m = &am->mod->me;
    if (tk_wanted(m, TK_NEVER "Tu")) tk_emit_never(am);
    if (tk_wanted(m, TK_BOX)) tk_emit_box(m, am->text);
    if (tk_wanted(m, TK_ERROR_TYPE)) tk_emit_error_type(m, am->text);
    if (tk_wanted(m, TK_CURRENT_COPY)) tk_emit_current_copy(m, am->text);
}
