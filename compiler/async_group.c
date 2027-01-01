#include "async_group.h"

/* Private helpers, defined by af_group_support when something refers to them. */
#define GR_BOX "_af_group_box"                  /* heap metadata of a boxed closure */
#define GR_BOX_DESTROY "_af_group_box_destroy"
#define GR_CHILD "_af_group_child"              /* adapter for nonthrowing children */

/* Value witness offsets. */
enum {
    GR_VW_DESTROY = 8,
    GR_VW_COPY = 16,
    GR_VW_GET_TAG = 48,
    GR_VW_SIZE = 64
};

/* Bits of the flags word of swift_task_create. The low byte is the priority. */
enum {
    GR_CHILD_TASK = 1 << 8,
    GR_ENQUEUE = 1 << 12,
    GR_ADD_PENDING = 1 << 13,
    GR_DISCARDING = 1 << 14,
    GR_SYNCHRONOUS_START = 1 << 16
};

/* Kinds of task option records. */
enum {
    GR_OPTION_SERIAL = 0,
    GR_OPTION_GROUP = 1,
    GR_OPTION_OWNED_EXECUTOR = 6,
    GR_OPTION_NAME = 7
};

/* Layout of AfGroupTask.scratch. */
enum {
    GRS_FLAGS = 0,
    GRS_RESULT = 8,
    GRS_CODE = 16,
    GRS_CONTEXT = 24,
    GRS_NAME = 32,
    GRS_RUN = 40,
    GRS_EXECUTOR = 48,
    GRS_HEAD = 64,              /* option list, then the task */
    GRS_SERIAL = 72,
    GRS_GROUP = 104,
    GRS_OWNED = 128,
    GRS_NAME_OPTION = 160,
    GRS_SIZE = 184
};
_Static_assert(GRS_SIZE <= AF_GROUP_SCRATCH, "scratch layout");

/* Sizes of the opaque runtime records, as swiftc reserves them. */
enum {
    GR_GROUP_BYTES = 256,
    GR_LET_BYTES = 640,
    GR_WAIT_BYTES = 40
};

static void gr_word(MeBuilder *m, int t, uint32_t word) { me_emit_u32(m, t, word); }
static void gr_mov(MeBuilder *m, int t, int to, int from) {
    if (to != from) gr_word(m, t, me_mov_x(to, from));
}
static void gr_call(MeBuilder *m, int t, const char *symbol) { me_emit_bl(m, t, symbol); }
static size_t gr_here(MeBuilder *m, int t) { MeSec *s = me_section(m, t); return s ? s->len : 0; }

static bool gr_discards(AfGroupKind kind) {
    return kind == AF_GROUP_DISCARDING || kind == AF_GROUP_THROWING_DISCARDING;
}
static bool gr_throws(AfGroupKind kind) {
    return kind == AF_GROUP_THROWING || kind == AF_GROUP_THROWING_DISCARDING;
}
static bool gr_kind(MeBuilder *m, AfGroupKind kind) {
    return (unsigned)kind <= AF_GROUP_THROWING_DISCARDING || me_fail(m, "unknown task group kind");
}

/* ---- Operands ---- */

static bool gr_mem(MeBuilder *m, AfMem mem) {
    return mem.base == 19 || (mem.base >= 22 && mem.base <= 29) || mem.base == 31 ||
           me_fail(m, "task group operand has a volatile base register");
}

static bool gr_slot(AfFunc *f, AfMem mem) {
    return mem.base == 22 || me_fail(af_builder(f), "task group operand is not a context slot");
}

/* A layout that is only known at run time must not come with a static one. */
static bool gr_type(AfFunc *f, AfType type) {
    MeBuilder *m = af_builder(f);
    if (type.meta.kind == AF_META_MEM) {
        if (!gr_slot(f, type.meta.mem)) return false;
    } else if (!type.meta.symbol || !*type.meta.symbol) {
        return me_fail(m, "task group type without metadata");
    }
    if (!type.abi) return true;
    CgAbiLayout l = cg_abi_layout_of(type.abi);
    if (l.is_resilient || l.resilience != CG_ABI_FIXED)
        return me_fail(m, "task group type has no fixed layout");
    return l.align <= 16 || me_fail(m, "task group type needs more than 16-byte alignment");
}

/* The address of a value: its memory, or the address stored there. */
static void gr_value(MeBuilder *m, int t, int reg, AfType type, AfMem mem) {
    if (type.abi) af_address(m, t, reg, mem);
    else af_load(m, t, reg, mem, 8);
}

/* Metadata that needs a call is resolved once, so that it can be loaded while
 * argument registers are live. */
static AfMeta gr_settle(AfFunc *f, AfMeta meta) {
    if (meta.kind != AF_META_ACCESSOR) return meta;
    MeBuilder *m = af_builder(f);
    AfMem slot = af_slot(f, 8, 8);
    af_meta(m, af_text(f), 0, meta);
    af_store(m, af_text(f), 0, slot, 8);
    return (AfMeta){.kind = AF_META_MEM, .mem = slot};
}

/* Call a value witness of the metadata in x(meta). Uses x9. */
static void gr_witness(MeBuilder *m, int t, int meta, uint32_t offset) {
    gr_word(m, t, 0xf85f8000u | ((uint32_t)meta << 5) | 9);     /* ldur x9, [meta, #-8] */
    gr_word(m, t, me_ldr_x_imm(9, 9, offset));
    gr_word(m, t, 0xd63f0120u);                                 /* blr x9 */
}

static void gr_destroy(AfFunc *f, AfType type, AfMem mem) {
    if (type.abi && !cg_abi_layout_of(type.abi).is_nontrivial) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    gr_value(m, t, 0, type, mem);
    af_meta(m, t, 1, type.meta);
    gr_witness(m, t, 1, GR_VW_DESTROY);
}

/* Task memory for a value of a type without static layout. extra is 1 for a T?,
 * which is at most one byte larger than a T. */
static void gr_allocate(AfFunc *f, AfType type, uint32_t extra, AfMem slot) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    af_meta(m, t, 8, type.meta);
    gr_word(m, t, 0xf85f8108u);                 /* ldur x8, [x8, #-8] */
    gr_word(m, t, me_ldr_x_imm(8, 8, GR_VW_SIZE));
    gr_word(m, t, me_add_imm(8, 8, 15 + extra));
    gr_word(m, t, 0x927ced00u);                 /* and x0, x8, #~15 */
    gr_call(m, t, "_swift_task_alloc");
    af_store(m, t, 0, slot, 8);
}

static void gr_free(AfFunc *f, AfMem slot) {
    af_load(af_builder(f), af_text(f), 0, slot, 8);
    gr_call(af_builder(f), af_text(f), "_swift_task_dealloc");
}

/* Go back to the enclosing function's executor. With keep, x20 survives. */
static void gr_home(AfFunc *f, bool has_home, AfMem home, bool keep, AfMem saved) {
    if (!has_home) return;
    if (keep) af_store(af_builder(f), af_text(f), 20, saved, 8);
    af_hop(f, home);
    if (keep) af_load(af_builder(f), af_text(f), 20, saved, 8);
}

/* Runtime entries that take the resume address in a register and resume our own
 * context, with an error in x20. */
static void gr_suspend(AfFunc *f, const char *symbol, int resume_reg) {
    af_suspend(f, &(AfSuspend){.symbol = symbol, .resume_reg = resume_reg, .context_reg = -1, .at = -1});
}

AfMeta af_void_meta(AfFunc *f) {
    if (!f) return (AfMeta){.kind = AF_META_MEM, .mem = {22, 0}};
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem slot = af_slot(f, 8, 8);
    af_meta(m, t, 9, (AfMeta){.kind = AF_META_SYMBOL, .symbol = "_$sytN"});
    af_store(m, t, 9, slot, 8);
    return (AfMeta){.kind = AF_META_MEM, .mem = slot};
}

/* ---- Group scopes ---- */

/* The parts of a group that do not depend on who created it. */
static bool gr_prepare(AfFunc *f, AfGroup *g, AfGroupKind kind, AfType element, const AfMem *home) {
    MeBuilder *m = af_builder(f);
    if (!g) return me_fail(m, "missing task group");
    memset(g, 0, sizeof(*g));
    if (!gr_kind(m, kind)) return false;
    g->kind = kind;
    if (home) {
        if (!gr_slot(f, *home)) return false;
        g->has_home = true;
        g->home = *home;
    }
    if (gr_discards(kind)) {
        g->element = (AfType){.abi = NULL, .meta = af_void_meta(f)};
        g->buffer = af_slot(f, 8, 8);           /* a Void? nobody reads */
    } else {
        if (!gr_type(f, element)) return false;
        g->element = element;
        g->element.meta = gr_settle(f, element.meta);
        if (element.abi) {
            CgAbiLayout optional;
            cg_abi_layout_optional(element.abi, &optional);
            g->buffer = af_slot(f, optional.size ? optional.size : 1, 16);
        } else {
            g->buffer = af_slot(f, 8, 8);
        }
    }
    g->wait = af_slot(f, GR_WAIT_BYTES, 16);
    g->saved = af_slot(f, 8, 8);
    return me_ok(m);
}

void af_group_begin(AfFunc *f, AfGroup *g, AfGroupKind kind, AfType element, const AfMem *home) {
    if (!f || !gr_prepare(f, g, kind, element, home)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem storage = af_slot(f, GR_GROUP_BYTES, 16);
    g->value = af_slot(f, 8, 8);
    if (gr_discards(kind)) {
        gr_word(m, t, me_movz_x(0, 1 << 8));    /* results are discarded */
        af_address(m, t, 1, storage);
        af_meta(m, t, 2, g->element.meta);
        gr_call(m, t, "_swift_taskGroup_initializeWithFlags");
    } else {
        af_address(m, t, 0, storage);
        af_meta(m, t, 1, g->element.meta);
        gr_call(m, t, "_swift_taskGroup_initialize");
    }
    af_address(m, t, 9, storage);
    af_store(m, t, 9, g->value, 8);
}

void af_group_adopt(AfFunc *f, AfGroup *g, AfGroupKind kind, AfType element, AfMem value,
                    const AfMem *home) {
    if (f && gr_slot(f, value) && gr_prepare(f, g, kind, element, home)) g->value = value;
}

/* Wait for a child, without going home. x20 is the error. */
static void gr_next(AfFunc *f, const AfGroup *g, AfMem out) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    gr_value(m, t, 0, g->element, out);
    af_load(m, t, 1, g->value, 8);
    af_address(m, t, 3, g->wait);
    gr_suspend(f, "_swift_taskGroup_wait_next_throwing", 2);
}

/* Join all children and drop their results. first, if any, is a slot that receives
 * the first error or zero. Later errors are dropped. */
static void gr_drain(AfFunc *f, const AfGroup *g, const AfMem *first) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfBlock loop = af_block(f), value = af_block(f), done = af_block(f);
    if (first) af_store(m, t, 31, *first, 8);
    if (!g->element.abi) gr_allocate(f, g->element, 1, g->buffer);
    af_place(f, loop);
    gr_next(f, g, g->buffer);
    if (g->kind == AF_GROUP_THROWING) {
        af_store(m, t, 20, g->saved, 8);
        af_branch_zero(f, 20, true, true, value);
        if (first) {
            AfBlock drop = af_block(f);
            af_load(m, t, 9, *first, 8);
            af_branch_zero(f, 9, true, false, drop);
            af_load(m, t, 9, g->saved, 8);
            af_store(m, t, 9, *first, 8);
            af_jump(f, loop);
            af_place(f, drop);
        }
        af_load(m, t, 0, g->saved, 8);
        gr_call(m, t, "_swift_errorRelease");
        af_jump(f, loop);
    }
    af_place(f, value);
    af_group_is_nil(f, g, g->buffer);
    af_branch_zero(f, 0, false, false, done);
    gr_destroy(f, g->element, g->buffer);
    af_jump(f, loop);
    af_place(f, done);
    if (!g->element.abi) gr_free(f, g->buffer);
}

/* Join the children of a discarding group. thrown is the body's error, borrowed, or
 * NULL. x20 is the error to throw: a child's, else a new reference to the body's. */
static void gr_wait_discarding(AfFunc *f, const AfGroup *g, const AfMem *thrown) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    af_address(m, t, 0, g->buffer);
    af_load(m, t, 1, g->value, 8);
    if (thrown) af_load(m, t, 2, *thrown, 8);
    else gr_mov(m, t, 2, 31);
    af_address(m, t, 4, g->wait);
    gr_suspend(f, "_swift_taskGroup_waitAll", 3);
}

static void gr_destroy_group(AfFunc *f, const AfGroup *g) {
    af_load(af_builder(f), af_text(f), 0, g->value, 8);
    gr_call(af_builder(f), af_text(f), "_swift_taskGroup_destroy");
}

void af_group_end(AfFunc *f, const AfGroup *g, AfMem error) {
    if (!f || !g || !gr_slot(f, error)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (gr_discards(g->kind)) {
        gr_wait_discarding(f, g, NULL);
        af_store(m, t, g->kind == AF_GROUP_THROWING_DISCARDING ? 20 : 31, error, 8);
    } else {
        gr_drain(f, g, NULL);
        af_store(m, t, 31, error, 8);
    }
    gr_home(f, g->has_home, g->home, false, g->saved);
    gr_destroy_group(f, g);
}

void af_group_fail(AfFunc *f, const AfGroup *g, AfMem error) {
    if (!f || !g || !gr_slot(f, error)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!gr_throws(g->kind)) { me_fail(m, "the body of this task group cannot throw"); return; }
    af_group_cancel_all(m, t, g->value);
    if (g->kind == AF_GROUP_THROWING_DISCARDING) {
        AfBlock kept = af_block(f);
        gr_wait_discarding(f, g, &error);
        af_store(m, t, 20, g->saved, 8);
        af_branch_zero(f, 20, true, true, kept);
        af_load(m, t, 0, error, 8);
        gr_call(m, t, "_swift_errorRelease");
        af_load(m, t, 9, g->saved, 8);
        af_store(m, t, 9, error, 8);
        af_place(f, kept);
    } else {
        gr_drain(f, g, NULL);
    }
    gr_home(f, g->has_home, g->home, false, g->saved);
    gr_destroy_group(f, g);
}

void af_group_run(AfFunc *f, AfGroupKind kind, AfType element, AfMem body,
                  AfType result, AfMem out, AfMem error, const AfMem *home) {
    if (!f || !gr_slot(f, body) || !gr_slot(f, out) || !gr_slot(f, error) || !gr_type(f, result)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    bool throws = gr_throws(kind);
    AfGroup g;
    AfCall call;
    AfBlock failed = -1, done = -1;
    result.meta = gr_settle(f, result.meta);
    af_group_begin(f, &g, kind, element, home);
    if (!me_ok(m)) return;
    af_call_begin(f, &call, (AfCallee){.kind = AF_CALLEE_CLOSURE, .mem = body, .throws = throws,
                                       .results = AF_RESULTS(0, 0)});
    gr_value(m, t, 0, result, out);
    af_address(m, t, 1, g.value);
    af_call_end(f, &call);
    if (throws) af_store(m, t, 20, error, 8);
    gr_home(f, g.has_home, g.home, false, g.saved);
    if (throws) {
        failed = af_block(f);
        done = af_block(f);
        af_load(m, t, 9, error, 8);
        af_branch_zero(f, 9, true, false, failed);
    }
    af_group_end(f, &g, error);
    if (kind == AF_GROUP_THROWING_DISCARDING) {
        /* A child failed after the body had produced its result. */
        af_load(m, t, 9, error, 8);
        af_branch_zero(f, 9, true, true, done);
        gr_destroy(f, result, out);
    }
    if (throws) {
        af_jump(f, done);
        af_place(f, failed);
        af_group_fail(f, &g, error);
        af_place(f, done);
    }
}

/* ---- Group operations ---- */

static void gr_simple(MeBuilder *m, int t, AfMem group, const char *symbol, bool flag) {
    if (!gr_mem(m, group)) return;
    af_load(m, t, 0, group, 8);
    gr_call(m, t, symbol);
    if (flag) gr_word(m, t, 0x12000000u);       /* and w0, w0, #1 */
}

void af_group_cancel_all(MeBuilder *m, int text, AfMem group) {
    gr_simple(m, text, group, "_swift_taskGroup_cancelAll", false);
}
void af_group_is_empty(MeBuilder *m, int text, AfMem group) {
    gr_simple(m, text, group, "_swift_taskGroup_isEmpty", true);
}
void af_group_is_cancelled(MeBuilder *m, int text, AfMem group) {
    gr_simple(m, text, group, "_swift_taskGroup_isCancelled", true);
}

static bool gr_iterable(AfFunc *f, const AfGroup *g) {
    if (!f || !g) return false;
    return !gr_discards(g->kind) ||
           me_fail(af_builder(f), "a discarding task group has no results");
}

void af_group_next(AfFunc *f, const AfGroup *g, AfMem out) {
    if (!gr_iterable(f, g) || !gr_slot(f, out)) return;
    gr_next(f, g, out);
    gr_home(f, g->has_home, g->home, g->kind == AF_GROUP_THROWING, g->saved);
}

void af_group_is_nil(AfFunc *f, const AfGroup *g, AfMem optional) {
    if (!gr_iterable(f, g) || !gr_slot(f, optional)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    gr_value(m, t, 0, g->element, optional);
    gr_word(m, t, me_movz_w(1, 1));             /* one empty case */
    af_meta(m, t, 2, g->element.meta);
    gr_witness(m, t, 2, GR_VW_GET_TAG);
}

void af_group_each(AfFunc *f, const AfGroup *g, AfMem item, AfBlock done,
                   AfMem error, AfBlock failed) {
    if (!gr_iterable(f, g) || !gr_slot(f, item)) return;
    af_group_next(f, g, item);
    if (g->kind == AF_GROUP_THROWING) {
        if (!gr_slot(f, error)) return;
        af_store(af_builder(f), af_text(f), 20, error, 8);
        af_branch_zero(f, 20, true, false, failed);
    }
    af_group_is_nil(f, g, item);
    af_branch_zero(f, 0, false, false, done);
}

void af_group_next_result(AfFunc *f, const AfGroup *g, AfMem out) {
    if (!gr_iterable(f, g) || !gr_slot(f, out)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (g->kind != AF_GROUP_THROWING) { me_fail(m, "only a throwing task group has nextResult"); return; }
    AfMem type = af_slot(f, 8, 8);
    /* Metadata of any Error, then of the group. */
    cg_emit_got_load_x(m, t, 9, "_$ss5ErrorMp");
    af_store(m, t, 9, type, 8);
    gr_word(m, t, me_movz_x(0, 1));             /* no class constraint */
    gr_mov(m, t, 1, 31);                        /* no superclass */
    gr_word(m, t, me_movz_x(2, 1));             /* one protocol */
    af_address(m, t, 3, type);
    gr_call(m, t, "_swift_getExistentialTypeMetadata");
    gr_mov(m, t, 2, 0);
    af_meta(m, t, 1, g->element.meta);
    cg_emit_got_load_x(m, t, 3, "_$ss5ErrorWS");
    gr_mov(m, t, 0, 31);
    gr_call(m, t, "_$sScgMa");
    af_store(m, t, 0, type, 8);

    /* The method is declared throwing but never throws. */
    AfCall call;
    af_call_begin(f, &call, (AfCallee){.kind = AF_CALLEE_SYMBOL, .throws = true,
                                       .symbol = "_$sScg10nextResults0B0Oyxq_GSgyYaKFTu",
                                       .results = AF_RESULTS(0, 0)});
    gr_value(m, t, 0, g->element, out);
    af_load(m, t, 1, type, 8);
    af_address(m, t, 20, g->value);
    af_call_end(f, &call);
    gr_home(f, g->has_home, g->home, false, g->saved);
}

void af_group_wait_all(AfFunc *f, const AfGroup *g) {
    if (!gr_iterable(f, g)) return;
    if (g->kind == AF_GROUP_THROWING) {
        AfMem first = af_slot(f, 8, 8);
        gr_drain(f, g, &first);
        gr_home(f, g->has_home, g->home, false, g->saved);
        af_load(af_builder(f), af_text(f), 20, first, 8);
    } else {
        gr_drain(f, g, NULL);
        gr_home(f, g->has_home, g->home, false, g->saved);
    }
}

/* ---- Adding children ---- */

static bool gr_check_task(MeBuilder *m, AfGroupKind kind, AfMem group, AfMeta element,
                          const AfGroupTask *task) {
    if (!task) return me_fail(m, "missing child task");
    if (!gr_kind(m, kind)) return false;
    if (task->throws && !gr_throws(kind)) return me_fail(m, "children of this task group cannot throw");
    if (task->scratch.off & 7) return me_fail(m, "misaligned task group scratch memory");
    if ((unsigned)task->priority > AF_PRIORITY_OPTIONAL) return me_fail(m, "unknown task priority kind");
    if ((unsigned)task->isolation_kind > AF_ISOLATION_EXECUTOR)
        return me_fail(m, "unknown task isolation kind");
    if (!gr_discards(kind)) {
        if (element.kind == AF_META_MEM) {
            if (!gr_mem(m, element.mem)) return false;
        } else if (!element.symbol || !*element.symbol) {
            return me_fail(m, "task group type without metadata");
        }
    }
    return gr_mem(m, group) && gr_mem(m, task->scratch) && gr_mem(m, task->operation) &&
           (task->priority < AF_PRIORITY_VALUE || gr_mem(m, task->priority_address)) &&
           (task->isolation_kind < AF_ISOLATION_ACTOR || gr_mem(m, task->isolation)) &&
           (!task->has_name || gr_mem(m, task->name)) &&
           (!task->has_executor || gr_mem(m, task->executor));
}

static void gr_copy(MeBuilder *m, int t, AfMem to, AfMem from, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; i += 8) {
        af_load(m, t, 9, af_at(from, i), 8);
        af_store(m, t, 9, af_at(to, i), 8);
    }
}

static void gr_flags(MeBuilder *m, int t, const AfGroupTask *task, uint32_t flags) {
    AfMem slot = af_at(task->scratch, GRS_FLAGS);
    bool optional = task->priority == AF_PRIORITY_OPTIONAL;
    size_t none = 0;
    if (task->priority == AF_PRIORITY_RAW) flags |= task->priority_raw;
    me_emit_mov_imm64(m, t, 9, flags);
    af_store(m, t, 9, slot, 8);
    if (task->priority == AF_PRIORITY_NONE || task->priority == AF_PRIORITY_RAW) return;
    if (optional) {
        gr_mov(m, t, 0, 31);
        gr_call(m, t, "_$sScPMa");
        gr_mov(m, t, 2, 0);
        af_load(m, t, 0, task->priority_address, 8);
        gr_word(m, t, me_movz_w(1, 1));
        gr_witness(m, t, 2, GR_VW_GET_TAG);
        none = me_emit_cbnz_w_ph(m, t, 0);
    }
    af_load(m, t, 20, task->priority_address, 8);
    gr_call(m, t, "_$sScP8rawValues5UInt8Vvg");
    af_load(m, t, 9, slot, 8);
    gr_word(m, t, 0xb3401c09u);                 /* bfxil x9, x0, #0, #8 */
    af_store(m, t, 9, slot, 8);
    if (optional) me_patch_cb(m, t, none, gr_here(m, t));
}

/* The executor pair to start on, zero for the generic one. The closure or the
 * caller keeps the actor alive. */
static void gr_isolation(MeBuilder *m, int t, const AfGroupTask *task) {
    AfMem pair = af_at(task->scratch, GRS_EXECUTOR);
    if (task->isolation_kind == AF_ISOLATION_EXECUTOR) {
        gr_copy(m, t, pair, task->isolation, 16);
        return;
    }
    af_store(m, t, 31, pair, 8);
    af_store(m, t, 31, af_at(pair, 8), 8);
    if (task->isolation_kind == AF_ISOLATION_NONE) return;
    if (task->isolation_kind == AF_ISOLATION_CLOSURE) {
        /* The isolation is the first capture, after the 16-byte heap header. */
        af_load(m, t, 9, af_at(task->scratch, GRS_CONTEXT), 8);
        gr_word(m, t, me_ldr_x_imm(20, 9, 16));
        gr_word(m, t, me_ldr_x_imm(21, 9, 24));
    } else {
        af_load(m, t, 20, task->isolation, 8);
        af_load(m, t, 21, af_at(task->isolation, 8), 8);
    }
    size_t none = me_emit_cbz_x_ph(m, t, 20);
    gr_mov(m, t, 0, 20);
    gr_call(m, t, "_swift_getObjectType");
    gr_mov(m, t, 1, 21);
    gr_call(m, t, "_$sScA15unownedExecutorScevgTj");
    af_store(m, t, 0, pair, 8);
    af_store(m, t, 1, af_at(pair, 8), 8);
    me_patch_cb(m, t, none, gr_here(m, t));
}

/* Start an option record: kind, then the record made before it. The new record
 * becomes the head of the list. */
static void gr_option(MeBuilder *m, int t, AfMem scratch, uint32_t at, uint16_t kind) {
    AfMem head = af_at(scratch, GRS_HEAD), record = af_at(scratch, at);
    gr_word(m, t, me_movz_x(9, kind));
    af_store(m, t, 9, record, 8);
    af_load(m, t, 9, head, 8);
    af_store(m, t, 9, af_at(record, 8), 8);
    af_address(m, t, 9, record);
    af_store(m, t, 9, head, 8);
}

static void gr_options(MeBuilder *m, int t, AfMem group, const AfGroupTask *task) {
    AfMem s = task->scratch, pair = af_at(s, GRS_EXECUTOR);
    size_t skip;
    af_store(m, t, 31, af_at(s, GRS_HEAD), 8);
    if (task->isolation_kind != AF_ISOLATION_NONE) {
        af_load(m, t, 10, pair, 8);
        af_load(m, t, 11, af_at(pair, 8), 8);
        gr_word(m, t, 0xaa0b0149u);             /* orr x9, x10, x11 */
        skip = me_emit_cbz_x_ph(m, t, 9);
        gr_copy(m, t, af_at(s, GRS_SERIAL + 16), pair, 16);
        gr_option(m, t, s, GRS_SERIAL, GR_OPTION_SERIAL);
        me_patch_cb(m, t, skip, gr_here(m, t));
    }
    gr_copy(m, t, af_at(s, GRS_GROUP + 16), group, 8);
    gr_option(m, t, s, GRS_GROUP, GR_OPTION_GROUP);
    if (task->has_executor) {
        af_load(m, t, 0, task->executor, 8);
        skip = me_emit_cbz_x_ph(m, t, 0);
        gr_call(m, t, "_swift_unknownObjectRetain");    /* the task owns it */
        gr_copy(m, t, af_at(s, GRS_OWNED + 16), task->executor, 16);
        gr_option(m, t, s, GRS_OWNED, GR_OPTION_OWNED_EXECUTOR);
        me_patch_cb(m, t, skip, gr_here(m, t));
    }
    if (task->has_name) {
        /* The runtime copies the characters out of a temporary array. */
        af_store(m, t, 31, af_at(s, GRS_NAME), 8);
        af_load(m, t, 0, task->name, 8);
        af_load(m, t, 1, af_at(task->name, 8), 8);
        skip = me_emit_cbz_x_ph(m, t, 1);
        gr_call(m, t, "_$sSS11utf8CStrings15ContiguousArrayVys4Int8VGvg");
        af_store(m, t, 0, af_at(s, GRS_NAME), 8);
        gr_word(m, t, me_add_imm(9, 0, 32));
        af_store(m, t, 9, af_at(s, GRS_NAME_OPTION + 16), 8);
        gr_option(m, t, s, GRS_NAME_OPTION, GR_OPTION_NAME);
        me_patch_cb(m, t, skip, gr_here(m, t));
    }
}

/* The runtime wants children that report errors in x20. A nonthrowing one is
 * boxed behind an adapter that reports none. */
static void gr_box(MeBuilder *m, int t, AfMem closure) {
    me_emit_adr_sym(m, t, 0, GR_BOX);
    gr_word(m, t, me_add_imm(0, 0, 16));
    gr_word(m, t, me_movz_x(1, 32));
    gr_word(m, t, me_movz_x(2, 7));
    gr_call(m, t, "_swift_allocObject");
    for (uint32_t i = 0; i < 16; i += 8) {
        af_load(m, t, 9, af_at(closure, i), 8);
        gr_word(m, t, me_str_x_imm(9, 0, 16 + i));
    }
    me_emit_adr_sym(m, t, 9, GR_CHILD "Tu");
    af_store(m, t, 9, closure, 8);
    af_store(m, t, 0, af_at(closure, 8), 8);
}

void af_group_add(MeBuilder *m, int t, AfGroupKind kind, AfMem group, AfMeta element,
                  const AfGroupTask *task) {
    if (!gr_check_task(m, kind, group, element, task)) return;
    AfMem s = task->scratch, pair = af_at(s, GRS_EXECUTOR), handle = af_at(s, GRS_HEAD);
    size_t refused = 0, end = 0, skip;

    if (task->unless_cancelled) {
        af_load(m, t, 0, group, 8);
        gr_word(m, t, me_movz_w(1, 0));         /* not unconditionally */
        gr_call(m, t, "_swift_taskGroup_addPending");
        gr_word(m, t, 0x12000000u);             /* and w0, w0, #1 */
        refused = me_emit_cbz_w_ph(m, t, 0);
    }

    if (gr_discards(kind)) {
        af_meta(m, t, 0, (AfMeta){.kind = AF_META_SYMBOL, .symbol = "_$sytN"});
    } else {
        af_meta(m, t, 0, element);
    }
    af_store(m, t, 0, af_at(s, GRS_RESULT), 8);
    gr_copy(m, t, af_at(s, GRS_CODE), task->operation, 16);
    gr_flags(m, t, task, GR_CHILD_TASK | (task->immediate ? GR_SYNCHRONOUS_START : GR_ENQUEUE) |
                         (task->unless_cancelled ? 0 : GR_ADD_PENDING) |
                         (gr_discards(kind) ? GR_DISCARDING : 0));
    gr_isolation(m, t, task);

    /* An immediate child runs here if it is not isolated or if this thread already
     * is on its executor. Otherwise it is enqueued like any other. */
    if (task->immediate) {
        af_load(m, t, 0, pair, 8);
        af_load(m, t, 1, af_at(pair, 8), 8);
        gr_word(m, t, me_movz_x(9, 1));
        size_t here = me_emit_cbz_x_ph(m, t, 0);
        gr_mov(m, t, 2, 31);
        gr_call(m, t, "_swift_task_isCurrentExecutorWithFlags");
        gr_word(m, t, 0x92400009u);             /* and x9, x0, #1 */
        me_patch_cb(m, t, here, gr_here(m, t));
        af_store(m, t, 9, af_at(s, GRS_RUN), 8);
        skip = me_emit_cbnz_x_ph(m, t, 9);
        af_load(m, t, 10, af_at(s, GRS_FLAGS), 8);
        gr_word(m, t, 0xb274014au);             /* orr x10, x10, #0x1000 */
        af_store(m, t, 10, af_at(s, GRS_FLAGS), 8);
        me_patch_cb(m, t, skip, gr_here(m, t));
    }
    if (!task->throws) gr_box(m, t, af_at(s, GRS_CODE));
    gr_options(m, t, group, task);

    af_load(m, t, 0, af_at(s, GRS_FLAGS), 8);
    af_load(m, t, 1, af_at(s, GRS_HEAD), 8);
    af_load(m, t, 2, af_at(s, GRS_RESULT), 8);
    af_load(m, t, 3, af_at(s, GRS_CODE), 8);
    af_load(m, t, 4, af_at(s, GRS_CONTEXT), 8);
    gr_call(m, t, "_swift_task_create");
    af_store(m, t, 0, handle, 8);
    if (task->has_name) {
        af_load(m, t, 0, af_at(s, GRS_NAME), 8);
        gr_call(m, t, "_swift_release");
    }
    if (task->immediate) {
        af_load(m, t, 9, af_at(s, GRS_RUN), 8);
        skip = me_emit_cbz_x_ph(m, t, 9);
        af_load(m, t, 0, handle, 8);
        af_load(m, t, 1, pair, 8);
        af_load(m, t, 2, af_at(pair, 8), 8);
        gr_call(m, t, "_swift_task_immediate");
        me_patch_cb(m, t, skip, gr_here(m, t));
    }
    af_load(m, t, 0, handle, 8);
    gr_call(m, t, "_swift_release");            /* the group keeps the child alive */
    gr_word(m, t, me_movz_w(0, 1));

    if (task->unless_cancelled) {
        end = me_emit_b_ph(m, t);
        me_patch_cb(m, t, refused, gr_here(m, t));
        af_load(m, t, 0, af_at(task->operation, 8), 8);
        gr_call(m, t, "_swift_release");
        gr_word(m, t, me_movz_w(0, 0));
        me_patch_b(m, t, end, gr_here(m, t));
    }
}

/* ---- async let ---- */

void af_async_let_begin(AfFunc *f, AfAsyncLet *let, AfType type, AfMem operation, bool throws,
                        const AfMem *home) {
    if (!f) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    if (!let) { me_fail(m, "missing async let"); return; }
    memset(let, 0, sizeof(*let));
    if (!gr_type(f, type) || !gr_slot(f, operation) || (home && !gr_slot(f, *home))) return;
    type.meta = gr_settle(f, type.meta);
    let->type = type;
    let->throws = throws;
    if (home) {
        let->has_home = true;
        let->home = *home;
    }
    let->record = af_slot(f, GR_LET_BYTES, 16);
    let->wait = af_slot(f, GR_WAIT_BYTES, 16);
    let->saved = af_slot(f, 8, 8);
    if (type.abi) {
        uint32_t size = cg_abi_layout_of(type.abi).size;
        let->value = af_slot(f, size ? size : 1, 16);
    } else {
        let->value = af_slot(f, 8, 8);
        gr_allocate(f, type, 0, let->value);
    }
    AfMem box = {0};
    if (!throws) {
        /* The same shape as the heap box, for the same adapter. */
        box = af_slot(f, 32, 16);
        gr_copy(m, t, af_at(box, 16), operation, 16);
    }
    af_address(m, t, 0, let->record);
    gr_mov(m, t, 1, 31);                        /* no options */
    af_meta(m, t, 2, type.meta);
    if (throws) {
        af_load(m, t, 3, operation, 8);
        af_load(m, t, 4, af_at(operation, 8), 8);
    } else {
        me_emit_adr_sym(m, t, 3, GR_CHILD "Tu");
        af_address(m, t, 4, box);
    }
    gr_value(m, t, 5, type, let->value);
    gr_call(m, t, "_swift_asyncLet_begin");
}

static void gr_let_wait(AfFunc *f, const AfAsyncLet *let, const char *symbol, bool keep) {
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    af_address(m, t, 0, let->record);
    gr_value(m, t, 1, let->type, let->value);
    af_address(m, t, 3, let->wait);
    gr_suspend(f, symbol, 2);
    gr_home(f, let->has_home, let->home, keep, let->saved);
}

void af_async_let_get(AfFunc *f, const AfAsyncLet *let) {
    if (!f || !let) return;
    gr_let_wait(f, let, let->throws ? "_swift_asyncLet_get_throwing" : "_swift_asyncLet_get",
                let->throws);
}

void af_async_let_copy(AfFunc *f, const AfAsyncLet *let, AfMem out) {
    if (!f || !let || !gr_slot(f, out)) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    gr_value(m, t, 0, let->type, out);
    gr_value(m, t, 1, let->type, let->value);
    af_meta(m, t, 2, let->type.meta);
    gr_witness(m, t, 2, GR_VW_COPY);
}

void af_async_let_finish(AfFunc *f, const AfAsyncLet *let) {
    if (!f || !let) return;
    gr_let_wait(f, let, "_swift_asyncLet_finish", false);
    if (!let->type.abi) gr_free(f, let->value);
}

void af_async_lets_finish(AfFunc *f, const AfAsyncLet *lets, size_t count) {
    if (!f || (count && !lets)) return;
    while (count) af_async_let_finish(f, &lets[--count]);
}

/* ---- Private helpers ---- */

static bool gr_wanted(MeBuilder *m, const char *symbol) {
    int index = me_find_sym(m, symbol);
    return index >= 0 && m->syms[index].sec_idx < 0;
}

/* Call the boxed nonthrowing closure, then report success. x20 is a heap box or
 * a slot of the parent, which nobody frees before we return. */
static void gr_emit_child(AfModule *am) {
    AfFunc *f = af_begin(am, &(AfOptions){.symbol = GR_CHILD, .linkage = AF_LOCAL, .throws = true});
    if (!f) return;
    MeBuilder *m = af_builder(f);
    int t = af_text(f);
    AfMem closure = af_slot(f, 16, 8), out = af_slot(f, 8, 8);
    af_store(m, t, 0, out, 8);
    gr_copy(m, t, closure, (AfMem){20, 16}, 16);
    AfCall call;
    af_call_begin(f, &call, (AfCallee){.kind = AF_CALLEE_CLOSURE, .mem = closure,
                                       .results = AF_RESULTS(0, 0)});
    af_load(m, t, 0, out, 8);
    af_call_end(f, &call);
    af_return(f);
    af_end(f);
}

static void gr_emit_box(AfModule *am) {
    MeBuilder *m = &am->mod->me;
    int t = am->text, data = me_sec(m, "__DATA", "__const", 3, S_REGULAR);
    me_align(m, data, 3);
    me_def_here(m, GR_BOX, data, false, false, false);
    me_emit_ptr(m, data, GR_BOX_DESTROY);
    me_emit_u64(m, data, 0);                    /* no value witnesses */
    me_emit_u64(m, data, 1024);                 /* a local heap variable */
    me_emit_u64(m, data, 16);                   /* offset of the first capture */
    me_emit_u64(m, data, 0);                    /* no capture description */

    me_align(m, t, 2);
    me_def_here(m, GR_BOX_DESTROY, t, false, false, false);     /* the box is in x20 */
    gr_word(m, t, 0xa9bf7bfdu);                 /* stp x29, x30, [sp, #-16]! */
    gr_word(m, t, me_add_imm(29, 31, 0));
    gr_word(m, t, me_ldr_x_imm(0, 20, 24));
    gr_call(m, t, "_swift_release");
    gr_mov(m, t, 0, 20);
    gr_word(m, t, me_movz_x(1, 32));
    gr_word(m, t, me_movz_x(2, 7));
    gr_word(m, t, 0xa8c17bfdu);                 /* ldp x29, x30, [sp], #16 */
    me_emit_b(m, t, "_swift_deallocObject");
}

void af_group_support(AfModule *am) {
    MeBuilder *m = &am->mod->me;
    if (gr_wanted(m, GR_CHILD "Tu")) gr_emit_child(am);
    if (gr_wanted(m, GR_BOX)) gr_emit_box(am);
}
