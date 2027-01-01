#include "../compiler/async_task.h"
#include <assert.h>
#include <unistd.h>

/*
 * The emitted object defines generic wrappers around the emitters of async_task.h.
 * A Swift client declares them with @_silgen_name and compares them with the
 * library, in parts that run side by side.
 */

static CgModule *module;
static AfModule async;
static MeBuilder *m;
static int t;

static void word(uint32_t w) { me_emit_u32(m, t, w); }
static AfMeta meta_at(AfMem mem) { return (AfMeta){.kind = AF_META_MEM, .mem = mem}; }
static AfType type_at(AfMem mem) { return (AfType){.meta = meta_at(mem)}; }

/* Synchronous wrappers. The frame holds task scratch at 0, x0-x8 at 160, locals
 * at 232 and the saved registers at 304. */
enum { S_ARGS = 160, S_LOCAL = 232, S_FRAME = 336 };
static AfMem sp(uint32_t off) { return (AfMem){31, off}; }
static AfMem arg(int i) { return sp(S_ARGS + 8 * (uint32_t)i); }

static void enter(const char *name) {
    me_align(m, t, 2);
    me_def_here(m, name, t, true, false, false);
    word(me_sub_imm(31, 31, S_FRAME));
    af_store(m, t, 20, sp(304), 8);
    af_store(m, t, 21, sp(312), 8);
    af_store(m, t, 29, sp(320), 8);
    af_store(m, t, 30, sp(328), 8);
    word(me_add_imm(29, 31, 320));
    for (int i = 0; i <= 8; ++i) af_store(m, t, i, arg(i), 8);
}

static void leave(bool throws) {
    af_load(m, t, 20, sp(304), 8);
    if (!throws) af_load(m, t, 21, sp(312), 8);
    af_load(m, t, 29, sp(320), 8);
    af_load(m, t, 30, sp(328), 8);
    word(me_add_imm(31, 31, S_FRAME));
    word(0xd65f03c0u);
}

static void retain(AfMem mem) {
    af_load(m, t, 0, mem, 8);
    me_emit_bl(m, t, "_swift_retain");
}

static void emit_create(void) {
    static const struct { const char *name; bool detached, immediate, throws; } all[] = {
        {"_tk_init", false, false, false}, {"_tk_init_throws", false, false, true},
        {"_tk_detached", true, false, false}, {"_tk_detached_throws", true, false, true},
        {"_tk_immediate", false, true, false}, {"_tk_immediate_throws", false, true, true},
        {"_tk_immediate_detached", true, true, false}, {"_tk_immediate_detached_throws", true, true, true},
    };
    AfMem handle = sp(S_LOCAL);
    for (size_t i = 0; i < sizeof(all) / sizeof(*all); ++i) {
        enter(all[i].name);
        af_task_create(m, t, &(AfTaskInit){
            .operation = arg(5), .result = meta_at(arg(7)), .throws = all[i].throws,
            .detached = all[i].detached, .immediate = all[i].immediate,
            .priority = AF_PRIORITY_OPTIONAL, .priority_address = arg(2),
            .isolation_kind = AF_ISOLATION_CLOSURE, .has_name = true, .name = arg(0),
            .has_executor = true, .executor = arg(3), .scratch = sp(0)}, &handle);
        af_load(m, t, 0, handle, 8);
        leave(false);
    }
    for (int throws = 0; throws < 2; ++throws) {
        enter(throws ? "_tk_discard_throws" : "_tk_discard");
        retain(arg(1));
        af_task_create(m, t, &(AfTaskInit){.operation = arg(0), .result = meta_at(arg(2)),
                                           .throws = throws, .scratch = sp(0)}, NULL);
        leave(false);
    }
    enter("_tk_high");
    retain(arg(1));
    af_task_create(m, t, &(AfTaskInit){.operation = arg(0), .result = meta_at(arg(2)),
        .priority = AF_PRIORITY_RAW, .priority_raw = 0x19, .scratch = sp(0)}, &handle);
    af_load(m, t, 0, handle, 8);
    leave(false);

    enter("_tk_exact");
    retain(arg(2));
    af_task_create(m, t, &(AfTaskInit){.operation = arg(1), .result = meta_at(arg(3)),
        .priority = AF_PRIORITY_VALUE, .priority_address = arg(0), .scratch = sp(0)}, &handle);
    af_load(m, t, 0, handle, 8);
    leave(false);

    /* Operations emitted here, without captures. */
    static const AfMeta int_type = {.kind = AF_META_SYMBOL, .symbol = "_$sSiN"};
    AfMem closure = sp(S_LOCAL + 8);
    enter("_tk_own_actor");
    me_emit_adr_sym(m, t, 9, "_tk_body_mainTu");
    me_emit_adr_sym(m, t, 10, "_tk_body_anyTu");
    word(0xf100001fu);  /* cmp x0, #0 */
    word(0x9a890149u);  /* csel x9, x10, x9, eq */
    af_store(m, t, 9, closure, 8);
    af_store(m, t, 31, af_at(closure, 8), 8);
    af_task_create(m, t, &(AfTaskInit){.operation = closure, .result = int_type,
        .isolation_kind = AF_ISOLATION_ACTOR, .isolation = arg(0), .scratch = sp(0)}, &handle);
    af_load(m, t, 0, handle, 8);
    leave(false);

    enter("_tk_own_executor");
    me_emit_adr_sym(m, t, 9, "_tk_body_otherTu");
    me_emit_adr_sym(m, t, 10, "_tk_body_failTu");
    word(0xf100085fu);  /* cmp x2, #2 */
    word(0x9a890149u);
    af_store(m, t, 9, closure, 8);
    af_store(m, t, 31, af_at(closure, 8), 8);
    af_task_create(m, t, &(AfTaskInit){.operation = closure, .result = int_type, .throws = true,
        .detached = true, .isolation_kind = AF_ISOLATION_EXECUTOR, .isolation = arg(0),
        .scratch = sp(0)}, &handle);
    af_load(m, t, 0, handle, 8);
    leave(false);
}

static void emit_sync(void) {
    enter("_tk_cancel");
    af_task_cancel(m, t, arg(0));
    leave(false);
    enter("_tk_cancelled");
    af_task_is_cancelled(m, t, arg(0), false);
    leave(false);
    enter("_tk_cancelled_deep");
    af_task_is_cancelled(m, t, arg(0), true);
    leave(false);
    enter("_tk_is_cancelled");
    af_current_is_cancelled(m, t);
    leave(false);
    enter("_tk_check");
    af_check_cancellation(m, t);
    leave(true);
    enter("_tk_priority");
    af_current_priority(m, t, arg(8));
    leave(false);
    enter("_tk_base_priority");
    af_base_priority(m, t, arg(8));
    leave(false);
    enter("_tk_local_get");
    af_task_local_get(m, t, arg(0), type_at(arg(1)), arg(8));
    leave(false);
    enter("_tk_local_sync");
    af_task_local_with_sync(m, t, arg(0), type_at(arg(1)), arg(2), arg(3), true, type_at(arg(5)), arg(8));
    leave(true);
    enter("_tk_current_sync");
    af_with_current_task_sync(m, t, arg(0), true, type_at(arg(2)), arg(8));
    leave(true);
}

/* Async wrappers keep x0-x7 in slots. */
static AfMem args;
static AfMem in(int i) { return af_at(args, 8 * (uint32_t)i); }

static AfFunc *begin(const char *name, bool throws) {
    AfFunc *f = af_begin(&async, &(AfOptions){.symbol = name, .linkage = AF_PUBLIC,
                                             .throws = throws, .stack_bytes = AF_TASK_SCRATCH});
    assert(f);
    args = af_slot(f, 64, 8);
    for (int i = 0; i < 8; ++i) af_store(m, t, i, in(i), 8);
    return f;
}

/* Return, or pass on the error in x20. */
static void end(AfFunc *f, bool throws) {
    if (throws) {
        AfBlock ok = af_block(f);
        af_branch_zero(f, 20, true, true, ok);
        af_throw(f);
        af_place(f, ok);
    }
    af_return(f);
    af_end(f);
}

static void emit_async(void) {
    CgAbiType integer = cg_abi_type_prim(CG_ABI_INT), string = cg_abi_type_prim(CG_ABI_STRING);
    AfType int_type = {&integer, {.kind = AF_META_SYMBOL, .symbol = "_$sSiN"}};
    AfType string_type = {&string, {.kind = AF_META_SYMBOL, .symbol = "_$sSSN"}};
    AfFunc *f;

    for (int throws = 0; throws < 2; ++throws) {
        f = begin(throws ? "_tk_value_throws" : "_tk_value", throws);
        af_task_value(f, in(1), type_at(in(2)), throws, in(0));
        end(f, throws);
        f = begin(throws ? "_tk_result_throws" : "_tk_result", false);
        af_task_result(f, in(1), meta_at(in(2)), throws, (AfType){0}, in(0));
        end(f, false);
        f = begin(throws ? "_tk_handler_throws" : "_tk_handler", throws);
        af_with_cancellation_handler(f, in(1), throws, in(3), type_at(in(5)), in(0));
        end(f, throws);
        f = begin(throws ? "_tk_local_with_throws" : "_tk_local_with", throws);
        af_task_local_with(f, in(1), type_at(in(2)), in(3), in(4), throws, type_at(in(6)), in(0));
        end(f, throws);
    }
    f = begin("_tk_value_int", false);
    AfMem out = af_slot(f, 16, 8);
    af_task_value(f, in(0), int_type, false, out);
    af_load(m, t, 0, out, 8);
    end(f, false);
    f = begin("_tk_value_string", true);
    out = af_slot(f, 16, 8);
    af_task_value(f, in(0), string_type, true, out);
    AfBlock ok = af_block(f);
    af_branch_zero(f, 20, true, true, ok);
    af_throw(f);
    af_place(f, ok);
    af_load(m, t, 0, out, 8);
    af_load(m, t, 1, af_at(out, 8), 8);
    end(f, false);

    /* Creation from async code, with native scratch and with a slot. */
    f = begin("_tk_async_create", false);
    AfMem handle = af_slot(f, 8, 8);
    af_task_create(m, t, &(AfTaskInit){
        .operation = in(5), .result = meta_at(in(7)), .throws = true,
        .priority = AF_PRIORITY_OPTIONAL, .priority_address = in(2),
        .isolation_kind = AF_ISOLATION_CLOSURE, .has_name = true, .name = in(0),
        .has_executor = true, .executor = in(3), .scratch = sp(0)}, &handle);
    af_load(m, t, 0, handle, 8);
    end(f, false);
    f = begin("_tk_round_trip", true);
    handle = af_slot(f, 8, 8);
    AfMem scratch = af_slot(f, AF_TASK_SCRATCH, 8), error = af_slot(f, 8, 8);
    retain(in(2));
    af_task_create(m, t, &(AfTaskInit){.operation = in(1), .result = meta_at(in(3)),
                                       .throws = true, .scratch = scratch}, &handle);
    af_task_value(f, handle, type_at(in(3)), true, in(0));
    af_store(m, t, 20, error, 8);
    af_load(m, t, 0, handle, 8);
    me_emit_bl(m, t, "_swift_release");
    af_load(m, t, 20, error, 8);
    end(f, true);

    static const struct { const char *name; uint16_t probe; bool throws, fail; } bodies[] = {
        {"_tk_body_main", 0, false, false}, {"_tk_body_any", 2, false, false},
        {"_tk_body_other", 1, true, false}, {"_tk_body_fail", 1, true, true},
    };
    for (size_t i = 0; i < sizeof(bodies) / sizeof(*bodies); ++i) {
        f = begin(bodies[i].name, bodies[i].throws);
        word(me_movz_x(0, bodies[i].probe));
        me_emit_bl(m, t, "_tk_probe");
        AfMem seen = af_slot(f, 8, 8);
        af_store(m, t, 0, seen, 8);
        af_yield(f);
        if (bodies[i].fail) {
            AfMem current = af_slot(f, 8, 8);
            me_emit_bl(m, t, "_swift_task_getCurrent");
            af_store(m, t, 0, current, 8);
            af_task_cancel(m, t, current);
            af_check_cancellation(m, t);
            word(me_mov_x(20, 21));
            AfBlock ok = af_block(f);
            af_branch_zero(f, 20, true, true, ok);
            af_throw(f);
            af_place(f, ok);
        }
        af_load(m, t, 0, in(0), 8);
        af_load(m, t, 9, seen, 8);
        word(me_add_imm(9, 9, 1));
        word(me_str_x_imm(9, 0, 0));
        end(f, false);
    }

    f = begin("_tk_yield", false);
    af_yield(f);
    end(f, false);
    f = begin("_tk_sleep", true);
    af_sleep_nanoseconds(f, in(0), true);
    end(f, true);
    f = begin("_tk_sleep_old", false);
    af_sleep_nanoseconds(f, in(0), false);
    end(f, false);

    /* duration or deadline, tolerance, clock, C, C: Clock */
    f = begin("_tk_sleep_for", true);
    AfClock clock = {meta_at(in(3)), meta_at(in(4)), in(2)};
    AfMem tolerance = in(1);
    af_sleep_for(f, &clock, in(0), &tolerance);
    end(f, true);
    f = begin("_tk_sleep_until", true);
    clock = (AfClock){meta_at(in(3)), meta_at(in(4)), in(2)};
    tolerance = in(1);
    af_sleep_until(f, &clock, in(0), &tolerance);
    end(f, true);
    f = begin("_tk_sleep_for_nil", true);
    clock = (AfClock){meta_at(in(2)), meta_at(in(3)), in(1)};
    af_sleep_for(f, &clock, in(0), NULL);
    end(f, true);
    f = begin("_tk_sleep_for_default", true);
    AfMem address = af_slot(f, 8, 8);
    af_address(m, t, 9, in(0));
    af_store(m, t, 9, address, 8);
    af_sleep_for(f, NULL, address, NULL);
    end(f, true);
    f = begin("_tk_sleep_until_default", true);
    af_sleep_until(f, NULL, in(0), NULL);
    end(f, true);

    /* A binding as a scope around an ordinary call. */
    f = begin("_tk_local_string", false);
    out = af_slot(f, 16, 8);
    AfMem ignored = af_slot(f, 8, 8);
    af_task_local_push(m, t, in(0), string_type, in(1));
    AfCall call;
    af_call_begin(f, &call, (AfCallee){.kind = AF_CALLEE_CLOSURE, .mem = in(3)});
    af_address(m, t, 0, ignored);
    af_call_end(f, &call);
    af_task_local_get(m, t, in(0), string_type, out);
    af_task_local_pop(m, t);
    af_load(m, t, 0, out, 8);
    af_load(m, t, 1, af_at(out, 8), 8);
    end(f, false);

    f = begin("_tk_current", true);
    af_with_current_task(f, in(1), true, type_at(in(3)), in(0));
    end(f, true);
}

/* Refusals leave a reason and no object. */
static void test_refusals(void) {
    for (int i = 0; i < 9; ++i) {
        CgModule *mod = calloc(1, sizeof(*mod));
        assert(mod);
        cg_mod_init(mod, "Refused");
        cg_mod_ensure_header(mod);
        MeBuilder *b = &mod->me;
        int text = mod->secs.text;
        AfModule am;
        af_module_init(&am, mod);
        AfTaskInit init = {.operation = sp(160), .result = meta_at(sp(176)), .scratch = sp(0)};
        AfFunc *f = NULL;
        switch (i) {
            case 0: init.operation.base = 9; break;
            case 1: init.scratch.off = 4; break;
            case 2: init.priority = AF_PRIORITY_VALUE; init.priority_address = (AfMem){0, 0}; break;
            case 3: init.result = (AfMeta){.kind = AF_META_SYMBOL}; break;
            case 4: init.isolation_kind = (AfIsolationKind)9; break;
            case 5: init.has_name = true; init.name = (AfMem){20, 0}; break;
            default: f = af_begin(&am, &(AfOptions){.symbol = "_f"}); break;
        }
        if (i < 6) af_task_create(b, text, &init, NULL);
        if (i == 6) af_sleep_nanoseconds(f, sp(0), true);
        if (i == 7) af_task_value(f, (AfMem){19, 0}, (AfType){0}, true, af_slot(f, 8, 8));
        if (i == 8) af_with_current_task(f, sp(0), true, (AfType){0}, af_slot(f, 8, 8));
        assert(!me_ok(b) && me_error(b));
        /* Everything after a failure, or without a function, does nothing. */
        af_yield(f);
        af_yield(NULL);
        af_task_value(NULL, sp(0), (AfType){0}, false, sp(0));
        af_sleep_for(NULL, NULL, sp(0), NULL);
        af_end(f);
        af_task_support(&am);
        af_module_finish(&am);
        assert(!cg_mod_write_obj(mod, "Refused.o", CG_PLAT_MACOS));
        af_module_free(&am);
        cg_mod_free(mod);
        free(mod);
    }
}

static const char declarations[] =
    "import Foundation\n"
    "import Synchronization\n"
    "\n"
    "@_silgen_name(\"tk_init\") func tkInit<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, @_inheritActorContext _ body: sending @escaping @isolated(any) () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"tk_init_throws\") func tkInitThrows<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, @_inheritActorContext _ body: sending @escaping @isolated(any) () async throws -> T) -> Task<T, any Error>\n"
    "@_silgen_name(\"tk_detached\") func tkDetached<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, _ body: sending @escaping @isolated(any) () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"tk_detached_throws\") func tkDetachedThrows<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, _ body: sending @escaping @isolated(any) () async throws -> T) -> Task<T, any Error>\n"
    "@_silgen_name(\"tk_immediate\") func tkImmediate<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, @_inheritActorContext _ body: sending @escaping @isolated(any) () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"tk_immediate_throws\") func tkImmediateThrows<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, @_inheritActorContext _ body: sending @escaping @isolated(any) () async throws -> T) -> Task<T, any Error>\n"
    "@_silgen_name(\"tk_immediate_detached\") func tkImmediateDetached<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, _ body: sending @escaping @isolated(any) () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"tk_immediate_detached_throws\") func tkImmediateDetachedThrows<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, _ body: sending @escaping @isolated(any) () async throws -> T) -> Task<T, any Error>\n"
    "@_silgen_name(\"tk_discard\") func tkDiscard<T: Sendable>(_ body: @escaping @Sendable () async -> T)\n"
    "@_silgen_name(\"tk_discard_throws\") func tkDiscardThrows<T: Sendable>(_ body: @escaping @Sendable () async throws -> T)\n"
    "@_silgen_name(\"tk_high\") func tkHigh<T: Sendable>(_ body: @escaping @Sendable () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"tk_exact\") func tkExact<T: Sendable>(_ priority: TaskPriority, _ body: @escaping @Sendable () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"tk_async_create\") func tkAsyncCreate<T: Sendable>(_ name: String?, _ priority: TaskPriority?, _ executor: (any TaskExecutor)?, _ body: sending @escaping @isolated(any) () async throws -> T) async -> Task<T, any Error>\n"
    "@_silgen_name(\"tk_round_trip\") func tkRoundTrip<T: Sendable>(_ body: @escaping @Sendable () async throws -> T) async throws -> T\n"
    "@_silgen_name(\"tk_own_actor\") func tkOwnActor(_ actor: (any Actor)?) -> Task<Int, Never>\n"
    "@_silgen_name(\"tk_own_executor\") func tkOwnExecutor(_ executor: UnownedSerialExecutor, _ mode: Int) -> Task<Int, any Error>\n"
    "\n"
    "@_silgen_name(\"tk_value\") func tkValue<T: Sendable>(_ task: Task<T, Never>) async -> T\n"
    "@_silgen_name(\"tk_value_throws\") func tkValueThrows<T: Sendable>(_ task: Task<T, any Error>) async throws -> T\n"
    "@_silgen_name(\"tk_value_int\") func tkValueInt(_ task: Task<Int, Never>) async -> Int\n"
    "@_silgen_name(\"tk_value_string\") func tkValueString(_ task: Task<String, any Error>) async throws -> String\n"
    "@_silgen_name(\"tk_result\") func tkResult<T: Sendable>(_ task: Task<T, Never>) async -> Result<T, Never>\n"
    "@_silgen_name(\"tk_result_throws\") func tkResultThrows<T: Sendable>(_ task: Task<T, any Error>) async -> Result<T, any Error>\n"
    "@_silgen_name(\"tk_cancel\") func tkCancel<T: Sendable, E: Error>(_ task: Task<T, E>)\n"
    "@_silgen_name(\"tk_cancelled\") func tkCancelled<T: Sendable, E: Error>(_ task: Task<T, E>) -> Bool\n"
    "@_silgen_name(\"tk_cancelled_deep\") func tkCancelledDeep<T: Sendable, E: Error>(_ task: Task<T, E>) -> Bool\n"
    "\n"
    "@_silgen_name(\"tk_is_cancelled\") func tkIsCancelled() -> Bool\n"
    "@_silgen_name(\"tk_check\") func tkCheck() throws\n"
    "@_silgen_name(\"tk_priority\") func tkPriority() -> TaskPriority\n"
    "@_silgen_name(\"tk_base_priority\") func tkBasePriority() -> TaskPriority?\n"
    "@_silgen_name(\"tk_yield\") func tkYield() async\n"
    "@_silgen_name(\"tk_sleep\") func tkSleep(_ nanoseconds: UInt64) async throws\n"
    "@_silgen_name(\"tk_sleep_old\") func tkSleepOld(_ nanoseconds: UInt64) async\n"
    "@_silgen_name(\"tk_sleep_for\") func tkSleepFor<C: Clock>(_ duration: C.Duration, _ tolerance: C.Duration?, _ clock: C) async throws\n"
    "@_silgen_name(\"tk_sleep_for_nil\") func tkSleepForNil<C: Clock>(_ duration: C.Duration, _ clock: C) async throws\n"
    "@_silgen_name(\"tk_sleep_for_default\") func tkSleepForDefault(_ duration: Duration) async throws\n"
    "@_silgen_name(\"tk_sleep_until\") func tkSleepUntil<C: Clock>(_ deadline: C.Instant, _ tolerance: C.Duration?, _ clock: C) async throws\n"
    "@_silgen_name(\"tk_sleep_until_default\") func tkSleepUntilDefault(_ deadline: ContinuousClock.Instant) async throws\n"
    "\n"
    "@_silgen_name(\"tk_handler\") func tkHandler<T>(_ body: () async -> T, _ handler: @Sendable () -> Void) async -> T\n"
    "@_silgen_name(\"tk_handler_throws\") func tkHandlerThrows<T>(_ body: () async throws -> T, _ handler: @Sendable () -> Void) async throws -> T\n"
    "\n"
    "// T alone would be found through the object, so its metadata is passed as a value.\n"
    "@_silgen_name(\"tk_local_get\") func localGet<T: Sendable>(_ local: TaskLocal<T>, _ type: T.Type) -> T\n"
    "@_silgen_name(\"tk_local_with\") func localWith<T: Sendable, R>(_ local: TaskLocal<T>, _ type: T.Type, _ value: __owned T, _ body: () async -> R) async -> R\n"
    "@_silgen_name(\"tk_local_with_throws\") func localWithThrows<T: Sendable, R>(_ local: TaskLocal<T>, _ type: T.Type, _ value: __owned T, _ body: () async throws -> R) async throws -> R\n"
    "@_silgen_name(\"tk_local_sync\") func localSync<T: Sendable, R>(_ local: TaskLocal<T>, _ type: T.Type, _ value: __owned T, _ body: () throws -> R) throws -> R\n"
    "func tkLocalGet<T: Sendable>(_ local: TaskLocal<T>) -> T { localGet(local, T.self) }\n"
    "func tkLocalWith<T: Sendable, R>(_ local: TaskLocal<T>, _ value: T, _ body: () async -> R) async -> R { await localWith(local, T.self, value, body) }\n"
    "func tkLocalWithThrows<T: Sendable, R>(_ local: TaskLocal<T>, _ value: T, _ body: () async throws -> R) async throws -> R { try await localWithThrows(local, T.self, value, body) }\n"
    "func tkLocalSync<T: Sendable, R>(_ local: TaskLocal<T>, _ value: T, _ body: () throws -> R) throws -> R { try localSync(local, T.self, value, body) }\n"
    "@_silgen_name(\"tk_local_string\") func tkLocalString<R>(_ local: TaskLocal<String>, _ value: __owned String, _ body: () async -> R) async -> String\n"
    "\n"
    "@_silgen_name(\"tk_current_sync\") func tkCurrentSync<T>(_ body: (UnsafeCurrentTask?) throws -> T) throws -> T\n"
    "@_silgen_name(\"tk_current\") func tkCurrent<T>(_ body: (UnsafeCurrentTask?) async throws -> T) async throws -> T\n"
    "\n"
    "// Shared helpers.\n"
    "struct Counts: Sendable { var made = 0, freed = 0 }\n"
    "let counts = Mutex(Counts())\n"
    "final class Token: Sendable, Equatable {\n"
    "    let id: Int\n"
    "    init(_ id: Int) { self.id = id; counts.withLock { $0.made += 1 } }\n"
    "    deinit { counts.withLock { $0.freed += 1 } }\n"
    "    static func == (a: Token, b: Token) -> Bool { a.id == b.id }\n"
    "}\n"
    "func settle(_ line: Int = #line) async {\n"
    "    for i in 0..<4000 {\n"
    "        if counts.withLock({ $0.made == $0.freed }) { return }\n"
    "        if i < 200 { await Task.yield() } else { try? await Task.sleep(nanoseconds: 1_000_000) }\n"
    "    }\n"
    "    let c = counts.withLock { $0 }\n"
    "    fatalError(\"line \\(line): \\(c.made) tokens made, \\(c.freed) freed\")\n"
    "}\n"
    "struct Large: Sendable, Equatable {\n"
    "    var a = 1, b = 2.5, c = \"a string that lives on the heap\", d = 4, e = 5, f = 6\n"
    "    var token: Token\n"
    "    var g = 7, h = 8, i = 9, j = UInt8(10)\n"
    "    init(_ n: Int) { a = n; token = Token(n) }\n"
    "}\n"
    "struct Empty: Sendable, Equatable {}\n"
    "struct Opaque: Sendable, Equatable { var when: Date; var id: UUID; var url: URL }\n"
    "enum Problem: Error, Equatable { case number(Int), text(String), token(Token) }\n"
    "actor Room {\n"
    "    var log: [Int] = []\n"
    "    func add(_ n: Int) { log.append(n) }\n"
    "}\n"
    "final class QueueExecutor: TaskExecutor {\n"
    "    let queue: DispatchQueue\n"
    "    let jobs = Mutex(0)\n"
    "    let token = Token(-1)\n"
    "    init(_ label: String) { queue = DispatchQueue(label: label) }\n"
    "    func enqueue(_ job: consuming ExecutorJob) {\n"
    "        let job = UnownedJob(job)\n"
    "        jobs.withLock { $0 += 1 }\n"
    "        queue.async { job.runSynchronously(on: self.asUnownedTaskExecutor()) }\n"
    "    }\n"
    "}\n"
    "enum Local {\n"
    "    @TaskLocal static var number = 0\n"
    "    @TaskLocal static var text = \"default text that is long enough for the heap\"\n"
    "    @TaskLocal static var token: Token? = nil\n"
    "    @TaskLocal static var large: Large? = nil\n"
    "    @TaskLocal static var opaque = Opaque(when: .distantPast, id: UUID(uuidString: \"00000000-0000-0000-0000-000000000001\")!, url: URL(string: \"file:///default\")!)\n"
    "}\n";

static const char create_tests[] =
    "func each<T: Sendable & Equatable>(_ make: @escaping @Sendable () -> T, _ line: Int = #line) async throws {\n"
    "    let expected = make()\n"
    "    for i in 0..<8 {\n"
    "        let pause = i % 2 == 0\n"
    "        let tasks: [Task<T, Never>] = [\n"
    "            tkInit(nil, nil, nil) { if pause { await Task.yield() }; return make() },\n"
    "            tkDetached(\"job \\(i) with a name that does not fit in a small string\", .low, nil) { if pause { await Task.yield() }; return make() },\n"
    "            tkImmediate(nil, nil, nil) { if pause { await Task.yield() }; return make() },\n"
    "            tkImmediateDetached(\"n\", nil, nil) { if pause { await Task.yield() }; return make() },\n"
    "            tkHigh { if pause { await Task.yield() }; return make() },\n"
    "        ]\n"
    "        for task in tasks {\n"
    "            let a = await tkValue(task), b = await task.value\n"
    "            precondition(a == expected && b == expected, \"line \\(line)\")\n"
    "            guard case .success(let c) = await tkResult(task) else { fatalError() }\n"
    "            precondition(c == expected)\n"
    "        }\n"
    "        let throwing: [Task<T, any Error>] = [\n"
    "            tkInitThrows(nil, nil, nil) { if pause { await Task.yield() }; return make() },\n"
    "            tkDetachedThrows(nil, .high, nil) { if pause { await Task.yield() }; return make() },\n"
    "            tkImmediateThrows(nil, nil, nil) { if pause { await Task.yield() }; return make() },\n"
    "            tkImmediateDetachedThrows(nil, nil, nil) { if pause { await Task.yield() }; return make() },\n"
    "            await tkAsyncCreate(\"async\", nil, nil) { if pause { await Task.yield() }; return make() },\n"
    "        ]\n"
    "        for task in throwing {\n"
    "            let a = try await tkValueThrows(task), b = try await task.value\n"
    "            precondition(a == expected && b == expected)\n"
    "            let c = try await tkResultThrows(task).get()\n"
    "            precondition(c == expected)\n"
    "        }\n"
    "        let direct = try await tkRoundTrip { if pause { await tkYield() }; return make() }\n"
    "        precondition(direct == expected)\n"
    "        tkDiscard { if pause { await Task.yield() }; return make() }\n"
    "        tkDiscardThrows { if pause { throw Problem.number(1) }; return make() }\n"
    "    }\n"
    "}\n"
    "\n"
    "func testTypes() async throws {\n"
    "    try await each { 42 }\n"
    "    try await each { -1.5 }\n"
    "    try await each { true }\n"
    "    try await each { \"short\" }\n"
    "    try await each { String(repeating: \"long \", count: 20) }\n"
    "    try await each { Token(7) }\n"
    "    await settle()\n"
    "    try await each { Large(3) }\n"
    "    await settle()\n"
    "    try await each { Empty() }\n"
    "    try await each { Optional<Token>.none }\n"
    "    try await each { [Large(1), Large(2)] }\n"
    "    await settle()\n"
    "    try await each { Opaque(when: Date(timeIntervalSince1970: 5), id: UUID(uuidString: \"00000000-0000-0000-0000-000000000009\")!, url: URL(string: \"https://localhost/a\")!) }\n"
    "    for _ in 0..<16 {\n"
    "        let unit: Task<Void, Never> = tkInit(nil, nil, nil) { await Task.yield() }\n"
    "        await tkValue(unit)\n"
    "        let any: Task<any Sendable, any Error> = tkInitThrows(nil, nil, nil) { Large(8) }\n"
    "        let value = try await tkValueThrows(any)\n"
    "        precondition((value as? Large)?.a == 8)\n"
    "        let number = tkInit(nil, nil, nil) { await Task.yield(); return 77 }\n"
    "        let n = await tkValueInt(number)\n"
    "        precondition(n == 77)\n"
    "        let text = String(repeating: \"t\", count: 40)\n"
    "        let string = tkInitThrows(nil, nil, nil) { await Task.yield(); return text }\n"
    "        let s = try await tkValueString(string)\n"
    "        precondition(s == text)\n"
    "        let bad: Task<String, any Error> = tkInitThrows(nil, nil, nil) { throw Problem.text(text) }\n"
    "        do { _ = try await tkValueString(bad); fatalError() } catch Problem.text(let t) { precondition(t == text) }\n"
    "    }\n"
    "    await settle()\n"
    "}\n"
    "\n"
    "func testErrors() async throws {\n"
    "    for i in 0..<40 {\n"
    "        let makers: [@Sendable () async -> Task<Large, any Error>] = [\n"
    "            { tkInitThrows(nil, nil, nil) { if i % 2 == 0 { await Task.yield() }; throw Problem.token(Token(i)) } },\n"
    "            { tkDetachedThrows(nil, nil, nil) { throw Problem.token(Token(i)) } },\n"
    "            { tkImmediateThrows(nil, nil, nil) { throw Problem.token(Token(i)) } },\n"
    "            { tkImmediateDetachedThrows(nil, nil, nil) { await Task.yield(); throw Problem.token(Token(i)) } },\n"
    "            { await tkAsyncCreate(nil, .high, nil) { await Task.yield(); throw Problem.token(Token(i)) } },\n"
    "        ]\n"
    "        for make in makers {\n"
    "            let task = await make()\n"
    "            do { _ = try await tkValueThrows(task); fatalError(\"missing error\") }\n"
    "            catch { precondition(error as? Problem == .token(Token(i))) }\n"
    "            guard case .failure(let error) = await tkResultThrows(task) else { fatalError() }\n"
    "            precondition(error as? Problem == .token(Token(i)))\n"
    "        }\n"
    "        do { let _: Token = try await tkRoundTrip { await Task.yield(); throw Problem.number(i) }; fatalError() }\n"
    "        catch { precondition(error as? Problem == .number(i)) }\n"
    "    }\n"
    "    await settle()\n"
    "}\n"
    "\n"
    "func testOptions() async throws {\n"
    "    // Names, priorities, task locals.\n"
    "    for i in 0..<24 {\n"
    "        let long = \"task number \\(i) with a rather long name\"\n"
    "        try await Local.$number.withValue(i + 1) {\n"
    "            let a = tkInit(long, .low, nil) { (Task.name, Local.number, Task.basePriority) }\n"
    "            let ra = await tkValue(a)\n"
    "            precondition(ra == (long, i + 1, .low))\n"
    "            let b = tkDetachedThrows(\"d\\(i)\", .high, nil) { await Task.yield(); return (Task.name, Local.number, Task.basePriority) }\n"
    "            let rb = try await tkValueThrows(b)\n"
    "            precondition(rb == (\"d\\(i)\", 0, .high))\n"
    "            let c = tkInitThrows(nil, nil, nil) { (Task.name, Local.number) }\n"
    "            let rc = try await tkValueThrows(c)\n"
    "            precondition(rc == (nil, i + 1))\n"
    "            let d = tkImmediate(long, .background, nil) { (Task.name, Local.number, Task.basePriority) }\n"
    "            let rd = await tkValue(d)\n"
    "            precondition(rd == (long, i + 1, .background))\n"
    "            let e = tkImmediateDetached(nil, .utility, nil) { (Task.name, Local.number, Task.basePriority) }\n"
    "            let re = await tkValue(e)\n"
    "            precondition(re == (nil, 0, .utility))\n"
    "            let f = tkHigh { (Local.number, Task.basePriority) }\n"
    "            let rf = await tkValue(f)\n"
    "            precondition(rf == (i + 1, .high))\n"
    "            for p in [TaskPriority.background, .utility, .medium, .high] {\n"
    "                let g = tkExact(p) { Task.basePriority }\n"
    "                let rg = await tkValue(g)\n"
    "                precondition(rg == p)\n"
    "            }\n"
    "            let h = await tkAsyncCreate(long, .utility, nil) { (Task.name, Local.number, Task.basePriority) }\n"
    "            let rh = try await tkValueThrows(h)\n"
    "            precondition(rh == (long, i + 1, .utility))\n"
    "        }\n"
    "    }\n"
    "    // An attached task inherits the priority of its creator, a detached one does not.\n"
    "    let outer = Task.detached(priority: .high) {\n"
    "        let a = await tkValue(tkInit(nil, nil, nil) { Task.basePriority })\n"
    "        let b = await tkValue(tkDetached(nil, nil, nil) { Task.basePriority })\n"
    "        return (a, b)\n"
    "    }\n"
    "    let inherited = await outer.value\n"
    "    precondition(inherited.0 == .high && inherited.1 != .high)\n"
    "}\n"
    "\n"
    "func testExecutors() async throws {\n"
    "    do {\n"
    "        let executor = QueueExecutor(\"preferred\")\n"
    "        for i in 0..<16 {\n"
    "            let queue = executor.queue\n"
    "            let work: @Sendable () async -> Int = {\n"
    "                dispatchPrecondition(condition: .onQueue(queue))\n"
    "                await Task.yield()\n"
    "                dispatchPrecondition(condition: .onQueue(queue))\n"
    "                return i\n"
    "            }\n"
    "            let a = await tkValue(tkInit(\"on queue\", nil, executor, work))\n"
    "            let b = await tkValue(tkDetached(nil, .high, executor, work))\n"
    "            let c = try await tkValueThrows(tkInitThrows(nil, nil, executor) { await work() })\n"
    "            let d = try await tkValueThrows(await tkAsyncCreate(\"both\", nil, executor) { await work() })\n"
    "            let e = await tkValue(tkImmediateDetached(\"later\", nil, executor) { await Task.yield(); dispatchPrecondition(condition: .onQueue(queue)); return i })\n"
    "            precondition(a == i && b == i && c == i && d == i && e == i)\n"
    "        }\n"
    "        precondition(executor.jobs.withLock { $0 } >= 100)\n"
    "        // The task alone keeps the executor alive.\n"
    "        let last = tkInit(nil, nil, QueueExecutor(\"temporary\")) { await Task.yield(); return 5 }\n"
    "        let five = await tkValue(last)\n"
    "        precondition(five == 5)\n"
    "    }\n"
    "    await settle()\n"
    "\n"
    "    // Isolation carried by the closure.\n"
    "    let room = Room()\n"
    "    for i in 0..<16 {\n"
    "        let a = tkInit(nil, nil, nil) { @MainActor in\n"
    "            MainActor.preconditionIsolated()\n"
    "            await Task.yield()\n"
    "            MainActor.preconditionIsolated()\n"
    "            return i\n"
    "        }\n"
    "        let ra = await tkValue(a)\n"
    "        precondition(ra == i)\n"
    "        try await room.exercise(i)\n"
    "    }\n"
    "    let log = await room.log\n"
    "    precondition(log == (0..<16).flatMap { [$0, $0 + 100, $0 + 200] })\n"
    "}\n"
    "extension Room {\n"
    "    func exercise(_ i: Int) async throws {\n"
    "        let a = tkInit(nil, .high, nil) { self.preconditionIsolated(); self.log.append(i); await Task.yield(); self.preconditionIsolated() }\n"
    "        await tkValue(a)\n"
    "        self.preconditionIsolated()\n"
    "        let b = tkInitThrows(\"n\", nil, nil) { self.preconditionIsolated(); self.log.append(i + 100) }\n"
    "        try await tkValueThrows(b)\n"
    "        // Already on this actor, so an immediate task runs before the call returns.\n"
    "        let before = log.count\n"
    "        let c = tkImmediate(nil, nil, nil) { self.preconditionIsolated(); self.log.append(i + 200); await Task.yield(); self.preconditionIsolated() }\n"
    "        precondition(log.count == before + 1)\n"
    "        await tkValue(c)\n"
    "    }\n"
    "}\n"
    "\n"
    "final class Order: @unchecked Sendable { var steps: [Int] = [] }\n"
    "@MainActor func testImmediateMain() async throws {\n"
    "    for _ in 0..<16 {\n"
    "        let order = Order()\n"
    "        order.steps.append(1)\n"
    "        let task = tkImmediate(nil, nil, nil) { @MainActor in\n"
    "            order.steps.append(2)\n"
    "            await Task.yield()\n"
    "            order.steps.append(4)\n"
    "            return Token(1)\n"
    "        }\n"
    "        order.steps.append(3)\n"
    "        _ = await tkValue(task)\n"
    "        precondition(order.steps == [1, 2, 3, 4], \"\\(order.steps)\")\n"
    "        // Not isolated: starts on this thread too.\n"
    "        let same = tkImmediateDetachedThrows(nil, nil, nil) { pthread_main_np() != 0 }\n"
    "        let main = try await tkValueThrows(same)\n"
    "        precondition(main)\n"
    "        // Isolated to another actor: enqueued.\n"
    "        let far = tkImmediate(nil, nil, nil) { @Other in Other.preconditionIsolated(); return pthread_main_np() == 0 }\n"
    "        let away = await tkValue(far)\n"
    "        precondition(away)\n"
    "    }\n"
    "    await settle()\n"
    "}\n"
    "@globalActor actor Other { static let shared = Other() }\n"
    "\n"
    "@_cdecl(\"tk_probe\") public func tkProbe(_ expected: Int) -> Int {\n"
    "    switch expected {\n"
    "    case 0: MainActor.preconditionIsolated(); return 100\n"
    "    case 1: Other.preconditionIsolated(); return 200\n"
    "    default: return 300\n"
    "    }\n"
    "}\n"
    "func testOwn() async throws {\n"
    "    for _ in 0..<32 {\n"
    "        let a = await tkValue(tkOwnActor(MainActor.shared))\n"
    "        let b = await tkValue(tkOwnActor(nil))\n"
    "        precondition(a == 101 && b == 301, \"\\(a) \\(b)\")\n"
    "        let c = try await tkValueThrows(tkOwnExecutor(Other.sharedUnownedExecutor, 1))\n"
    "        precondition(c == 201)\n"
    "        do { _ = try await tkValueThrows(tkOwnExecutor(Other.sharedUnownedExecutor, 2)); fatalError() }\n"
    "        catch is CancellationError {}\n"
    "    }\n"
    "}\n";

static const char task_tests[] =
    "func testCancel() async throws {\n"
    "    precondition(!tkIsCancelled())\n"
    "    try tkCheck()\n"
    "    for i in 0..<48 {\n"
    "        let task: Task<Bool, Never> = tkInit(nil, nil, nil) {\n"
    "            while !tkIsCancelled() { await tkYield() }\n"
    "            do { try tkCheck(); return false } catch is CancellationError { return Task.isCancelled } catch { return false }\n"
    "        }\n"
    "        precondition(!tkCancelled(task) && !tkCancelledDeep(task))\n"
    "        tkCancel(task)\n"
    "        precondition(tkCancelled(task) && tkCancelledDeep(task) && task.isCancelled)\n"
    "        let seen = await tkValue(task)\n"
    "        precondition(seen)\n"
    "        let sleeper: Task<Void, any Error> = tkInitThrows(nil, nil, nil) {\n"
    "            let token = Token(i)\n"
    "            defer { precondition(token.id == i) }\n"
    "            switch i % 5 {\n"
    "            case 0: try await tkSleep(30_000_000_000)\n"
    "            case 1: try await tkSleepForDefault(.seconds(30))\n"
    "            case 2: try await tkSleepForNil(.seconds(30), SuspendingClock())\n"
    "            case 3: try await tkSleepUntil(.now + .seconds(30), .seconds(1), ContinuousClock())\n"
    "            default: try await tkSleepFor(3000, 5, StepClock(token: token))\n"
    "            }\n"
    "        }\n"
    "        if i % 2 == 0 { await Task.yield() }\n"
    "        tkCancel(sleeper)\n"
    "        do { try await tkValueThrows(sleeper); fatalError(\"not cancelled\") } catch { precondition(error is CancellationError, \"\\(error)\") }\n"
    "    }\n"
    "    await settle()\n"
    "}\n"
    "\n"
    "// A clock whose types have nothing in common with the standard ones.\n"
    "struct StepClock: Clock {\n"
    "    struct Instant: InstantProtocol {\n"
    "        var step: Int, token: Token, pad = (1, 2, 3, 4)\n"
    "        static func < (a: Self, b: Self) -> Bool { a.step < b.step }\n"
    "        static func == (a: Self, b: Self) -> Bool { a.step == b.step }\n"
    "        func hash(into h: inout Hasher) { h.combine(step) }\n"
    "        func advanced(by d: Step) -> Self { .init(step: step + d.n, token: Token(step + d.n)) }\n"
    "        func duration(to o: Self) -> Step { Step(n: o.step - step) }\n"
    "    }\n"
    "    struct Step: DurationProtocol, ExpressibleByIntegerLiteral {\n"
    "        var n: Int\n"
    "        init(n: Int) { self.n = n }\n"
    "        init(integerLiteral n: Int) { self.n = n }\n"
    "        static let zero = Step(n: 0)\n"
    "        static func + (a: Step, b: Step) -> Step { Step(n: a.n + b.n) }\n"
    "        static func - (a: Step, b: Step) -> Step { Step(n: a.n - b.n) }\n"
    "        static func / (a: Step, b: Int) -> Step { Step(n: a.n / b) }\n"
    "        static func * (a: Step, b: Int) -> Step { Step(n: a.n * b) }\n"
    "        static func / (a: Step, b: Step) -> Double { Double(a.n) / Double(b.n) }\n"
    "        static func < (a: Step, b: Step) -> Bool { a.n < b.n }\n"
    "    }\n"
    "    let token: Token\n"
    "    static let calls = Mutex<[(Int, Int?)]>([])\n"
    "    var now: Instant { Instant(step: 1000, token: Token(1000)) }\n"
    "    var minimumResolution: Step { 1 }\n"
    "    func sleep(until deadline: Instant, tolerance: Step?) async throws {\n"
    "        precondition(deadline.step == deadline.token.id)\n"
    "        Self.calls.withLock { $0.append((deadline.step, tolerance?.n)) }\n"
    "        for _ in 1000..<deadline.step { try Task.checkCancellation(); await Task.yield() }\n"
    "    }\n"
    "}\n"
    "\n"
    "func testSleep() async throws {\n"
    "    let clock = ContinuousClock()\n"
    "    func atLeast(_ ms: Int, _ body: () async throws -> Void) async throws {\n"
    "        let start = clock.now\n"
    "        try await body()\n"
    "        let spent = start.duration(to: clock.now)\n"
    "        precondition(spent >= .milliseconds(ms), \"\\(spent)\")\n"
    "    }\n"
    "    for _ in 0..<4 {\n"
    "        try await atLeast(3) { try await tkSleep(3_000_000) }\n"
    "        try await atLeast(3) { await tkSleepOld(3_000_000) }\n"
    "        try await atLeast(3) { try await tkSleepForDefault(.milliseconds(3)) }\n"
    "        try await atLeast(3) { try await tkSleepFor(.milliseconds(3), .milliseconds(1), clock) }\n"
    "        try await atLeast(3) { try await tkSleepForNil(.milliseconds(3), clock) }\n"
    "        try await atLeast(3) { try await tkSleepUntil(clock.now + .milliseconds(3), nil, clock) }\n"
    "        try await atLeast(3) { try await tkSleepUntilDefault(clock.now + .milliseconds(3)) }\n"
    "        try await tkSleepFor(.milliseconds(1), nil, SuspendingClock())\n"
    "    }\n"
    "    for i in 0..<16 {\n"
    "        let step = StepClock(token: Token(i))\n"
    "        try await tkSleepFor(.init(n: i), 4, step)\n"
    "        try await tkSleepForNil(.init(n: i), step)\n"
    "        try await tkSleepUntil(step.now, 2, step)\n"
    "        let calls = StepClock.calls.withLock { let c = $0; $0 = []; return c }\n"
    "        precondition(calls.map(\\.0) == [1000 + i, 1000 + i, 1000] && calls.map(\\.1) == [4, nil, 2], \"\\(calls)\")\n"
    "    }\n"
    "    await settle()\n"
    "    for _ in 0..<200 { await tkYield() }\n"
    "}\n"
    "\n"
    "func testHandler() async throws {\n"
    "    // Not cancelled: never runs, and is gone afterwards.\n"
    "    let ran = Mutex(0)\n"
    "    for i in 0..<32 {\n"
    "        let token = Token(i)\n"
    "        let value = await tkHandler({ await Task.yield(); return Large(i) }) { ran.withLock { $0 += token.id + 1 } }\n"
    "        precondition(value.a == i)\n"
    "        do {\n"
    "            let _: Token = try await tkHandlerThrows({ await Task.yield(); throw Problem.token(Token(i)) }) { ran.withLock { $0 += token.id + 1 } }\n"
    "            fatalError()\n"
    "        } catch { precondition(error as? Problem == .token(Token(i))) }\n"
    "        let direct: Token = try await tkHandlerThrows({ Token(i) }) { ran.withLock { $0 += token.id + 1 } }\n"
    "        precondition(direct.id == i)\n"
    "    }\n"
    "    precondition(ran.withLock { $0 } == 0)\n"
    "    for i in 0..<48 {\n"
    "        let ran = Atomic(0), started = Atomic(false)\n"
    "        let box = Shared(ran: ran, started: started)\n"
    "        let throwing = i % 2 == 0\n"
    "        let task = Task<Int, any Error> {\n"
    "            let token = Token(i)\n"
    "            defer { // the handler is gone, a later cancellation finds nothing\n"
    "                precondition(box.ran.load(ordering: .sequentiallyConsistent) == 1)\n"
    "            }\n"
    "            // cancel() marks the task before it runs handlers. Leaving in between\n"
    "            // would skip the handler, also with the library, so wait for it.\n"
    "            if throwing {\n"
    "                return try await tkHandlerThrows({\n"
    "                    box.started.store(true, ordering: .sequentiallyConsistent)\n"
    "                    while box.ran.load(ordering: .sequentiallyConsistent) == 0 { await Task.yield() }\n"
    "                    precondition(Task.isCancelled)\n"
    "                    throw Problem.token(token)\n"
    "                }) { _ = box.ran.wrappingAdd(token.id == i ? 1 : 100, ordering: .sequentiallyConsistent) }\n"
    "            }\n"
    "            return await tkHandler({\n"
    "                box.started.store(true, ordering: .sequentiallyConsistent)\n"
    "                while box.ran.load(ordering: .sequentiallyConsistent) == 0 { await Task.yield() }\n"
    "                    precondition(Task.isCancelled)\n"
    "                return i\n"
    "            }) { _ = box.ran.wrappingAdd(1, ordering: .sequentiallyConsistent) }\n"
    "        }\n"
    "        while !box.started.load(ordering: .sequentiallyConsistent) { await Task.yield() }\n"
    "        task.cancel()\n"
    "        precondition(box.ran.load(ordering: .sequentiallyConsistent) == 1) // runs inside cancel()\n"
    "        do { let v = try await task.value; precondition(v == i && !throwing) }\n"
    "        catch { precondition(throwing && error as? Problem == .token(Token(i))) }\n"
    "        // Already cancelled: runs before the operation.\n"
    "        let late = Task {\n"
    "            while !Task.isCancelled { await Task.yield() }\n"
    "            let order = Mutex<[Int]>([])\n"
    "            let r = await tkHandler({ order.withLock { $0.append(2) }; return Token(3) }) { order.withLock { $0.append(1) } }\n"
    "            order.withLock { $0.append(r.id) }\n"
    "            return order.withLock { $0 }\n"
    "        }\n"
    "        late.cancel()\n"
    "        let order = await late.value\n"
    "        precondition(order == [1, 2, 3], \"\\(order)\")\n"
    "    }\n"
    "    await settle()\n"
    "}\n"
    "final class Shared: Sendable {\n"
    "    let ran: Atomic<Int>, started: Atomic<Bool>\n"
    "    init(ran: consuming Atomic<Int>, started: consuming Atomic<Bool>) { self.ran = ran; self.started = started }\n"
    "}\n"
    "\n"
    "func readLocals() -> (Int, String, Token?, Large?) {\n"
    "    (tkLocalGet(Local.$number), tkLocalGet(Local.$text), tkLocalGet(Local.$token), tkLocalGet(Local.$large))\n"
    "}\n"
    "func testLocals() async throws {\n"
    "    let initial = readLocals()\n"
    "    precondition(initial.0 == 0 && initial.1.hasPrefix(\"default\") && initial.2 == nil && initial.3 == nil)\n"
    "    precondition(tkLocalGet(Local.$opaque) == Local.opaque)\n"
    "    for i in 0..<32 {\n"
    "        let text = String(repeating: \"x\", count: 30 + i)\n"
    "        let total = await tkLocalWith(Local.$token, Token(i)) {\n"
    "            await Task.yield()\n"
    "            return await tkLocalWith(Local.$large, Large(i)) {\n"
    "                await Task.yield()\n"
    "                return await tkLocalWith(Local.$number, i) { () -> Int in\n"
    "                    await Task.yield()\n"
    "                    precondition(Local.token?.id == i && Local.large == Large(i) && Local.number == i)\n"
    "                    let r = readLocals()\n"
    "                    precondition(r.0 == i && r.2?.id == i && r.3 == Large(i))\n"
    "                    let child = await Task { readLocals().2?.id }.value\n"
    "                    precondition(child == i)\n"
    "                    return i * 2\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "        precondition(total == i * 2 && Local.token == nil && Local.large == nil && Local.number == 0)\n"
    "        let same = await tkLocalString(Local.$text, text) { await Task.yield(); precondition(Local.text == text); return 4 }\n"
    "        precondition(same == text && Local.text == initial.1)\n"
    "        do {\n"
    "            let _: Large = try await tkLocalWithThrows(Local.$token, Token(i)) { await Task.yield(); throw Problem.token(Local.token!) }\n"
    "            fatalError()\n"
    "        } catch { precondition(error as? Problem == .token(Token(i)) && Local.token == nil) }\n"
    "        let opaque = Opaque(when: Date(), id: UUID(), url: URL(string: \"https://localhost/\\(i)\")!)\n"
    "        let back = try await tkLocalWithThrows(Local.$opaque, opaque) { await Task.yield(); return tkLocalGet(Local.$opaque) }\n"
    "        precondition(back == opaque)\n"
    "        try syncLocals(i)\n"
    "    }\n"
    "    // Outside any task.\n"
    "    await withCheckedContinuation { c in\n"
    "        Thread.detachNewThread {\n"
    "            withUnsafeCurrentTask { precondition($0 == nil) }\n"
    "            for i in 0..<8 { try! syncLocals(i) }\n"
    "            c.resume()\n"
    "        }\n"
    "    }\n"
    "    await settle()\n"
    "}\n"
    "func syncLocals(_ i: Int) throws {\n"
    "    let r = try tkLocalSync(Local.$large, Large(i)) { () throws -> Large in\n"
    "        try tkLocalSync(Local.$number, i + 5) {\n"
    "            precondition(Local.number == i + 5 && tkLocalGet(Local.$number) == i + 5)\n"
    "            return tkLocalGet(Local.$large)!\n"
    "        }\n"
    "    }\n"
    "    precondition(r == Large(i) && Local.large == nil)\n"
    "    do {\n"
    "        try tkLocalSync(Local.$token, Token(i)) { throw Problem.token(Local.token!) }\n"
    "        fatalError()\n"
    "    } catch { precondition(error as? Problem == .token(Token(i))) }\n"
    "    precondition(Local.token == nil && Local.number == 0)\n"
    "}\n"
    "\n"
    "func testCurrent() async throws {\n"
    "    for i in 0..<32 {\n"
    "        let priority = try tkCurrentSync { $0!.priority }\n"
    "        precondition(priority == tkPriority() && priority == Task.currentPriority)\n"
    "        precondition(tkBasePriority() == Task.basePriority)\n"
    "        do { _ = try tkCurrentSync { _ -> Large in throw Problem.token(Token(i)) }; fatalError() }\n"
    "        catch { precondition(error as? Problem == .token(Token(i))) }\n"
    "        let large = try tkCurrentSync { task in precondition(task != nil); return Large(i) }\n"
    "        precondition(large.a == i)\n"
    "        let task = Task {\n"
    "            try await tkCurrent { task in\n"
    "                await Task.yield()\n"
    "                task!.cancel()\n"
    "                await Task.yield()\n"
    "                precondition(task!.isCancelled && Task.isCancelled)\n"
    "                if i % 2 == 0 { throw Problem.token(Token(i)) }\n"
    "                return Large(i)\n"
    "            }\n"
    "        }\n"
    "        do { let v = try await task.value; precondition(v.a == i && i % 2 == 1) }\n"
    "        catch { precondition(error as? Problem == .token(Token(i)) && i % 2 == 0) }\n"
    "        let high = await Task.detached(priority: .high) { (tkPriority(), tkBasePriority()) }.value\n"
    "        precondition(high == (.high, .high))\n"
    "    }\n"
    "    await withCheckedContinuation { c in\n"
    "        Thread.detachNewThread {\n"
    "            precondition(try! tkCurrentSync { $0 == nil } && tkBasePriority() == nil && !tkIsCancelled())\n"
    "            // A task created outside any task.\n"
    "            let done = DispatchSemaphore(value: 0)\n"
    "            tkDiscard { await Task.yield(); done.signal() }\n"
    "            done.wait()\n"
    "            let task = tkImmediate(\"from a thread\", nil, nil) { await Task.yield(); return Token(1) }\n"
    "            Task { let t = await tkValue(task); precondition(t.id == 1); c.resume() }\n"
    "        }\n"
    "    }\n"
    "    await settle()\n"
    "}\n"
    "\n"
    "@main struct Client {\n"
    "    static func main() async throws {\n"
    "        alarm(18)\n"
    "        switch CommandLine.arguments[1] {\n"
    "        case \"types\": try await testTypes()\n"
    "        case \"errors\": try await testErrors()\n"
    "        case \"options\": try await testOptions()\n"
    "        case \"executors\": try await testExecutors()\n"
    "        case \"immediate\": try await testImmediateMain()\n"
    "        case \"own\": try await testOwn()\n"
    "        case \"cancel\": try await testCancel()\n"
    "        case \"sleep\": try await testSleep()\n"
    "        case \"handler\": try await testHandler()\n"
    "        case \"locals\": try await testLocals()\n"
    "        case \"current\": try await testCurrent()\n"
    "        default: fatalError(\"unknown part\")\n"
    "        }\n"
    "        print(CommandLine.arguments[1], \"passed\")\n"
    "    }\n"
    "}\n";

static void run(const char *command) {
    int status = system(command);
    if (status) fprintf(stderr, "failed (%d): %s\n", status, command);
    assert(!status);
}

/* Compile this file with compiler/async_task.c, compiler/async_frame.c and
 * compiler/codegen_abi.c, then run it on arm64. --emit-only leaves the object and
 * the Swift client in the current directory. */
int main(int argc, char **argv) {
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "async_task.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    test_refusals();

    module = calloc(1, sizeof(*module));
    assert(module);
    cg_mod_init(module, "Tasks");
    cg_mod_ensure_header(module);
    af_module_init(&async, module);
    async.poison = true;
    m = &module->me;
    t = module->secs.text;
    emit_create();
    emit_sync();
    emit_async();
    af_task_support(&async);
    size_t size = m->secs[t].len;
    af_task_support(&async); /* nothing is left to do */
    assert(size == m->secs[t].len);
    af_module_finish(&async);
    if (!me_ok(m)) fprintf(stderr, "%s\n", me_error(m));
    assert(cg_mod_write_obj(module, "Tasks.o", CG_PLAT_MACOS));
    af_module_free(&async);
    cg_mod_free(module);
    free(module);

    FILE *file = fopen("Client.swift", "w");
    assert(file);
    const char *parts[] = {declarations, create_tests, task_tests};
    for (size_t i = 0; i < sizeof(parts) / sizeof(*parts); ++i) assert(fputs(parts[i], file) >= 0);
    assert(!fclose(file));
    printf("emitted task helpers (%zu bytes)\n", size);
    if (emit_only) return 0;

    run("for o in Onone O; do swiftc -$o -swift-version 6 -parse-as-library Client.swift Tasks.o "
        "-o client.$o & p=\"$p $!\"; done; for i in $p; do wait $i || exit 1; done");
    run("for o in Onone O; do for p in types errors options executors immediate own cancel sleep "
        "handler locals current; do echo $o $p; done; done | xargs -P 6 -L 1 sh -c "
        "'perl -e \"alarm 20; exec @ARGV\" leaks -quiet -atExit -- ./client.$0 $1 > log.$0.$1 2>&1 && "
        "grep -q \"$1 passed\" log.$0.$1 && grep -q \" 0 leaks for 0 total\" log.$0.$1 || "
        "{ echo $0 $1; tail -30 log.$0.$1; exit 255; }'");
    puts("22 client runs passed without leaks");
    run("rm -f Tasks.o Client.swift client.* log.*");
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
