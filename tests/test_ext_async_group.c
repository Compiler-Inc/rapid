/* Task groups and async let from compiler/async_group.c against a client built by
 * swiftc: its closures, functions, actors and groups call and are called by our code.
 *
 * Build: cc -std=c11 -Icompiler tests/test_ext_async_group.c compiler/async_group.c
 *        compiler/async_frame.c compiler/codegen_abi.c
 * Run on arm64: the program writes the objects and the client to a temporary directory,
 * builds the client at -Onone and at -O and runs its parts side by side.
 *   --emit-only DIR   only write the objects and client.swift to DIR */
#include "async_group.h"

#include <assert.h>
#include <unistd.h>

/* ---- A small assembler for the functions under test ---- */

enum { EQ = 0, GE = 10 };

typedef struct {
    AfModule *am;
    AfFunc *f;
    MeBuilder *m;
    int t;
} Ctx;

/* How a function sees its element type. The layout is unknown for DYNAMIC. */
typedef enum { DYNAMIC, STRING, INT, BIG, EMPTY, ELEMENTS } Element;

static CgAbiType layouts[ELEMENTS];

static void make_layouts(void) {
    layouts[STRING] = cg_abi_type_prim(CG_ABI_STRING);
    layouts[INT] = cg_abi_type_prim(CG_ABI_INT);
    CgAbiType fields[9];
    for (int i = 0; i < 8; ++i) fields[i] = cg_abi_type_prim(CG_ABI_INT);
    fields[8] = cg_abi_type_prim(CG_ABI_STRING);
    CgAbiLayout big, empty;
    cg_abi_layout_struct(fields, 9, &big);
    cg_abi_layout_struct(NULL, 0, &empty);
    layouts[BIG] = cg_abi_type_struct_val(&big);
    layouts[EMPTY] = cg_abi_type_struct_val(&empty);
    assert(big.size == 80 && empty.size == 0);
}

static AfType type_of(Element e, AfMem meta) {
    AfType type = {.meta = {.kind = AF_META_MEM, .mem = meta}};
    if (e != DYNAMIC) type.abi = &layouts[e];
    if (e == STRING) type.meta = (AfMeta){.kind = AF_META_SYMBOL, .symbol = "_$sSSN"};
    if (e == INT) type.meta = (AfMeta){.kind = AF_META_SYMBOL, .symbol = "_$sSiN"};
    if (e == BIG) type.meta = (AfMeta){.kind = AF_META_ACCESSOR, .symbol = "_$s6client3BigVMa"};
    return type;
}

static Ctx begin(AfModule *am, const char *name, bool throws, uint32_t incoming) {
    Ctx c = {.am = am};
    c.f = af_begin(am, &(AfOptions){.symbol = name, .linkage = AF_PUBLIC, .throws = throws,
                                    .incoming_bytes = incoming});
    assert(c.f);
    c.m = af_builder(c.f);
    c.t = af_text(c.f);
    return c;
}

static void finish(Ctx *c, const char *name) {
    if (!af_end(c->f)) {
        fprintf(stderr, "%s: %s\n", name, me_error(c->m));
        abort();
    }
}

static void word(Ctx *c, uint32_t w) { me_emit_u32(c->m, c->t, w); }
static AfMem slot(Ctx *c, uint32_t size) { return af_slot(c->f, size, size >= 16 ? 16 : 8); }
static void put(Ctx *c, int reg, AfMem to) { af_store(c->m, c->t, reg, to, 8); }
static void get(Ctx *c, int reg, AfMem from) { af_load(c->m, c->t, reg, from, 8); }
static void call(Ctx *c, const char *symbol) { me_emit_bl(c->m, c->t, symbol); }
static AfMem param(Ctx *c, int reg, uint32_t words) {
    AfMem mem = slot(c, 8 * words);
    for (uint32_t i = 0; i < words; ++i) put(c, reg + (int)i, af_at(mem, 8 * i));
    return mem;
}
static void branch_if_equal(Ctx *c, AfMem value, uint32_t constant, AfBlock block) {
    get(c, 9, value);
    word(c, 0xF100001Fu | constant << 10 | 9u << 5);        /* cmp x9, #constant */
    af_branch_cond(c->f, EQ, block);
}
static void add_one(Ctx *c, AfMem counter) {
    get(c, 9, counter);
    word(c, me_add_imm(9, 9, 1));
    put(c, 9, counter);
}
static void retain_error(Ctx *c, AfMem from, AfMem to) {
    get(c, 0, from);
    put(c, 0, to);
    call(c, "_swift_errorRetain");
}
/* Call a synchronous closure. The other arguments are already loaded. */
static void call_closure(Ctx *c, AfMem closure) {
    get(c, 9, closure);
    get(c, 20, af_at(closure, 8));
    word(c, 0xD63F0120u);                                   /* blr x9 */
}
static void value_address(Ctx *c, int reg, AfType type, AfMem mem) {
    if (type.abi) af_address(c->m, c->t, reg, mem);
    else get(c, reg, mem);
}
static void destroy(Ctx *c, AfType type, AfMem mem) {
    af_meta(c->m, c->t, 1, type.meta);
    word(c, me_mov_x(10, 1));
    value_address(c, 0, type, mem);
    word(c, me_mov_x(1, 10));
    word(c, 0xF85F8149u);                                   /* ldur x9, [x10, #-8] */
    word(c, me_ldr_x_imm(9, 9, 8));
    word(c, 0xD63F0120u);
}
/* Room for a T?, or a pointer to it in task memory. */
static AfMem optional(Ctx *c, AfType type) {
    if (type.abi) {
        CgAbiLayout l;
        cg_abi_layout_optional(type.abi, &l);
        return af_slot(c->f, l.size, 16);
    }
    AfMem mem = slot(c, 8);
    word(c, me_movz_x(0, 512));
    call(c, "_swift_task_alloc");
    put(c, 0, mem);
    return mem;
}
static void free_optional(Ctx *c, AfType type, AfMem mem) {
    if (type.abi) return;
    get(c, 0, mem);
    call(c, "_swift_task_dealloc");
}
/* The main actor's executor. The function continues there. */
static AfMem hop_main(Ctx *c) {
    AfMem home = slot(c, 16);
    call(c, "_swift_task_getMainExecutor");
    put(c, 0, home);
    put(c, 1, af_at(home, 8));
    af_hop(c->f, home);
    return home;
}
/* op = make(i), then group.addTask(operation: op) */
static void spawn(Ctx *c, AfGroupKind kind, AfMem group, AfMeta element, AfMem make, AfMem i,
                  bool throws, AfMem scratch) {
    AfMem op = slot(c, 16);
    get(c, 0, i);
    call_closure(c, make);
    put(c, 0, op);
    put(c, 1, af_at(op, 8));
    af_group_add(c->m, c->t, kind, group, element,
                 &(AfGroupTask){.operation = op, .throws = throws, .scratch = scratch});
}
static void spawn_all(Ctx *c, AfGroupKind kind, AfMem group, AfMeta element, AfMem make, AfMem n,
                      bool throws) {
    AfMem i = slot(c, 8), scratch = slot(c, AF_GROUP_SCRATCH);
    AfBlock loop = af_block(c->f), done = af_block(c->f);
    put(c, 31, i);
    af_place(c->f, loop);
    get(c, 9, i);
    get(c, 10, n);
    word(c, 0xEB0A013Fu);                                   /* cmp x9, x10 */
    af_branch_cond(c->f, GE, done);
    spawn(c, kind, group, element, make, i, throws, scratch);
    add_one(c, i);
    af_jump(c->f, loop);
    af_place(c->f, done);
}

/* ---- Functions under test ---- */

/* func f<T: Sendable>(_ n: Int, _ make: (Int) -> @Sendable () async [throws] -> T,
 *                     _ sink: (T) -> Void, _ mode: Int, _ error: any Error)
 *     async [throws] -> Int
 * The group's body is inline and returns how many results it has seen.
 * mode: 0 take all, 1 break after the first, 2 return after the first, 3 throw error
 * after the first, 4 cancelAll after the first and take the rest. */
static void emit_collect(AfModule *am, const char *name, AfGroupKind kind, bool main, Element e) {
    bool throws = kind == AF_GROUP_THROWING;
    Ctx c = begin(am, name, throws, 0);
    AfFunc *f = c.f;
    AfMem n = param(&c, 0, 1), make = param(&c, 1, 2), sink = param(&c, 3, 2),
          mode = param(&c, 5, 1), given = param(&c, 6, 1), meta = param(&c, 7, 1);
    AfMem count = slot(&c, 8), error = slot(&c, 8), home = {0};
    AfType type = type_of(e, meta);
    if (e == EMPTY) type.meta = af_void_meta(f);
    if (main) home = hop_main(&c);
    AfMem item = optional(&c, type);
    AfGroup g;
    af_group_begin(f, &g, kind, type, main ? &home : NULL);
    put(&c, 31, count);
    spawn_all(&c, kind, g.value, type.meta, make, n, throws);
    AfBlock next = af_block(f), done = af_block(f), failed = af_block(f), early = af_block(f),
            thrown = af_block(f), cancel = af_block(f);
    af_place(f, next);
    af_group_each(f, &g, item, done, error, failed);
    add_one(&c, count);
    value_address(&c, 0, type, item);
    call_closure(&c, sink);
    destroy(&c, type, item);
    branch_if_equal(&c, mode, 1, done);
    branch_if_equal(&c, mode, 2, early);
    if (throws) branch_if_equal(&c, mode, 3, thrown);
    branch_if_equal(&c, mode, 4, cancel);
    af_jump(f, next);

    af_place(f, cancel);
    af_group_cancel_all(c.m, c.t, g.value);
    af_jump(f, next);

    af_place(f, early);
    af_group_end(f, &g, error);
    free_optional(&c, type, item);
    get(&c, 0, count);
    word(&c, me_add_imm(0, 0, 100));
    af_return(f);

    af_place(f, thrown);
    if (throws) retain_error(&c, given, error);
    af_jump(f, failed);

    af_place(f, failed);
    if (throws) {
        af_group_fail(f, &g, error);
        free_optional(&c, type, item);
        get(&c, 20, error);
        af_throw(f);
    } else {
        af_unreachable(f);
    }

    af_place(f, done);
    af_group_end(f, &g, error);
    free_optional(&c, type, item);
    get(&c, 0, count);
    af_return(f);
    finish(&c, name);
}

/* func f(_ n: Int, _ make: (Int) -> @Sendable () async [throws] -> Void, _ mode: Int,
 *        _ error: any Error) async [throws] -> Int
 * mode: 0 fall off the end, 3 throw error, 4 cancelAll. */
static void emit_discard(AfModule *am, const char *name, AfGroupKind kind, bool main) {
    bool throws = kind == AF_GROUP_THROWING_DISCARDING;
    Ctx c = begin(am, name, throws, 0);
    AfFunc *f = c.f;
    AfMem n = param(&c, 0, 1), make = param(&c, 1, 2), mode = param(&c, 3, 1),
          given = param(&c, 4, 1), error = slot(&c, 8), home = {0};
    if (main) home = hop_main(&c);
    AfGroup g;
    af_group_begin(f, &g, kind, (AfType){0}, main ? &home : NULL);
    spawn_all(&c, kind, g.value, (AfMeta){0}, make, n, throws);
    AfBlock end = af_block(f), cancel = af_block(f), failed = af_block(f);
    branch_if_equal(&c, mode, 4, cancel);
    if (throws) {
        AfBlock body = af_block(f);
        branch_if_equal(&c, mode, 3, body);
        af_jump(f, end);
        af_place(f, body);
        retain_error(&c, given, error);
        af_group_fail(f, &g, error);
        af_jump(f, failed);
    } else {
        af_jump(f, end);
    }
    af_place(f, cancel);
    af_group_cancel_all(c.m, c.t, g.value);
    af_place(f, end);
    af_group_end(f, &g, error);
    get(&c, 9, error);
    af_branch_zero(f, 9, true, false, failed);
    get(&c, 0, n);
    af_return(f);
    af_place(f, failed);
    if (throws) {
        get(&c, 20, error);
        af_throw(f);
    } else {
        af_unreachable(f);
    }
    finish(&c, name);
}

/* func f<T: Sendable>(_ n: Int, _ make: (Int) -> @Sendable () async [throws] -> T,
 *                     _ after: (Bool) -> Void) async [throws]
 * waitForAll, then after(group.isEmpty), then another round. */
static void emit_wait(AfModule *am, const char *name, AfGroupKind kind, Element e) {
    bool throws = kind == AF_GROUP_THROWING;
    Ctx c = begin(am, name, throws, 0);
    AfFunc *f = c.f;
    AfMem n = param(&c, 0, 1), make = param(&c, 1, 2), after = param(&c, 3, 2),
          meta = param(&c, 5, 1), error = slot(&c, 8), first = slot(&c, 8);
    AfType type = type_of(e, meta);
    AfGroup g;
    AfBlock failed = af_block(f);
    af_group_begin(f, &g, kind, type, NULL);
    for (int round = 0; round < 2; ++round) {
        spawn_all(&c, kind, g.value, type.meta, make, n, throws);
        af_group_wait_all(f, &g);
        if (throws) put(&c, 20, first);
        else put(&c, 31, first);
        af_group_is_empty(c.m, c.t, g.value);
        call_closure(&c, after);
        get(&c, 9, first);
        af_branch_zero(f, 9, true, false, failed);
    }
    af_group_end(f, &g, error);
    af_return(f);
    af_place(f, failed);
    if (throws) {
        af_group_fail(f, &g, first);
        get(&c, 20, first);
        af_throw(f);
    } else {
        af_unreachable(f);
    }
    finish(&c, name);
}

/* func f<T: Sendable>(_ n: Int, _ make: (Int) -> @Sendable () async throws -> T,
 *                     _ sink: (consuming Result<T, any Error>?) -> Bool) async */
static void emit_results(AfModule *am, const char *name, Element e) {
    Ctx c = begin(am, name, false, 0);
    AfFunc *f = c.f;
    AfMem n = param(&c, 0, 1), make = param(&c, 1, 2), sink = param(&c, 3, 2),
          meta = param(&c, 5, 1), error = slot(&c, 8);
    AfType type = type_of(e, meta);
    AfMem out = type.abi ? slot(&c, 128) : optional(&c, type);
    AfGroup g;
    af_group_begin(f, &g, AF_GROUP_THROWING, type, NULL);
    spawn_all(&c, AF_GROUP_THROWING, g.value, type.meta, make, n, true);
    AfBlock next = af_block(f);
    af_place(f, next);
    af_group_next_result(f, &g, out);
    value_address(&c, 0, type, out);
    call_closure(&c, sink);
    word(&c, 0x12000000u);
    af_branch_zero(f, 0, false, false, next);
    af_group_end(f, &g, error);
    free_optional(&c, type, out);
    af_return(f);
    finish(&c, name);
}

/* func f<T: Sendable, R>(_ body: (inout Group) async [throws] -> R) async [throws] -> R
 * Discarding groups have no T. */
static void emit_run(AfModule *am, const char *name, AfGroupKind kind, bool main, Element e) {
    bool throws = kind == AF_GROUP_THROWING || kind == AF_GROUP_THROWING_DISCARDING;
    bool discards = kind == AF_GROUP_DISCARDING || kind == AF_GROUP_THROWING_DISCARDING;
    Ctx c = begin(am, name, throws, 0);
    AfFunc *f = c.f;
    AfMem out = param(&c, 0, 1), body = param(&c, 1, 2), first = param(&c, 3, 1),
          error = slot(&c, 8), home = {0};
    AfMem second = discards ? first : param(&c, 4, 1);
    if (main) home = hop_main(&c);
    /* A value of known layout is built in a slot and moved to the caller's memory. */
    uint32_t size = e == DYNAMIC ? 0 : cg_abi_layout_of(&layouts[e]).size;
    AfMem value = e == DYNAMIC ? out : slot(&c, size);
    af_group_run(f, kind, discards ? (AfType){0} : type_of(DYNAMIC, first), body,
                 type_of(e, second), value, error, main ? &home : NULL);
    if (throws) {
        AfBlock ok = af_block(f);
        get(&c, 9, error);
        af_branch_zero(f, 9, true, true, ok);
        get(&c, 20, error);
        af_throw(f);
        af_place(f, ok);
    }
    for (uint32_t i = 0; i < size; i += 8) {
        get(&c, 9, out);
        get(&c, 10, af_at(value, i));
        put(&c, 10, (AfMem){9, i});
    }
    af_return(f);
    finish(&c, name);
}

/* func f<T: Sendable>(_ group: inout Group) async [throws] -> T?   for a foreign group */
static void emit_next(AfModule *am, const char *name, AfGroupKind kind) {
    bool throws = kind == AF_GROUP_THROWING;
    Ctx c = begin(am, name, throws, 0);
    AfFunc *f = c.f;
    AfMem out = param(&c, 0, 1), address = param(&c, 1, 1), meta = param(&c, 2, 1), value = slot(&c, 8);
    get(&c, 9, address);
    word(&c, me_ldr_x_imm(9, 9, 0));
    put(&c, 9, value);
    AfGroup g;
    af_group_adopt(f, &g, kind, type_of(DYNAMIC, meta), value, NULL);
    af_group_next(f, &g, out);
    if (throws) {
        AfBlock ok = af_block(f);
        af_branch_zero(f, 20, true, true, ok);
        af_throw(f);
        af_place(f, ok);
    }
    af_return(f);
    finish(&c, name);
}

/* func f<T: Sendable>(_ group: inout Group, _ priority: TaskPriority?, _ name: String?,
 *     _ executor: (any TaskExecutor)?,
 *     _ operation: sending @escaping @isolated(any) () async [throws] -> T) -> Bool
 * An ordinary synchronous function. Discarding groups have no T. With an isolation other
 * than the closure's, the priority is not optional and that isolation takes the place of
 * the name. */
static void emit_add(AfModule *am, const char *name, AfGroupKind kind, bool unless, bool immediate,
                     bool plain, AfIsolationKind isolation) {
    bool throws = kind == AF_GROUP_THROWING || kind == AF_GROUP_THROWING_DISCARDING;
    bool discards = kind == AF_GROUP_DISCARDING || kind == AF_GROUP_THROWING_DISCARDING;
    MeBuilder *m = &am->mod->me;
    int t = am->text;
    enum { FRAME = 304, SCRATCH = 0, ARGS = 192, META = 256, SAVE = 272 };
    me_align(m, t, 2);
    me_def_here(m, name, t, true, false, false);
    me_emit_u32(m, t, me_sub_imm(31, 31, FRAME));
    me_emit_u32(m, t, 0xA90003E0u | (SAVE / 8) << 15 | 21u << 10 | 20);     /* stp x20, x21 */
    me_emit_u32(m, t, 0xA90003E0u | (SAVE / 8 + 2) << 15 | 30u << 10 | 29); /* stp x29, x30 */
    me_emit_u32(m, t, me_add_imm(29, 31, SAVE + 16));
    for (int i = 0; i < 8; ++i) af_store(m, t, i, (AfMem){31, ARGS + 8 * (uint32_t)i}, 8);
    if (!discards) {
        af_load(m, t, 9, (AfMem){31, FRAME}, 8);
        af_store(m, t, 9, (AfMem){31, META}, 8);
    }
    af_load(m, t, 9, (AfMem){31, ARGS}, 8);
    me_emit_u32(m, t, me_ldr_x_imm(9, 9, 0));
    af_store(m, t, 9, (AfMem){31, ARGS}, 8);                /* the group struct */
    AfGroupTask task = {
        .operation = {31, ARGS + 48}, .throws = throws, .unless_cancelled = unless,
        .immediate = immediate, .scratch = {31, SCRATCH},
        .isolation_kind = isolation, .isolation = {31, ARGS + 16},
    };
    if (plain) {
        task.priority = AF_PRIORITY_RAW;
        task.priority_raw = 0x19;
    } else if (isolation != AF_ISOLATION_CLOSURE) {
        task.priority = AF_PRIORITY_VALUE;
        task.priority_address = (AfMem){31, ARGS + 8};
    } else {
        task.priority = AF_PRIORITY_OPTIONAL;
        task.priority_address = (AfMem){31, ARGS + 8};
        task.has_name = task.has_executor = true;
        task.name = (AfMem){31, ARGS + 16};
        task.executor = (AfMem){31, ARGS + 32};
    }
    af_group_add(m, t, kind, (AfMem){31, ARGS},
                 (AfMeta){.kind = AF_META_MEM, .mem = {31, META}}, &task);
    me_emit_u32(m, t, 0xA94003E0u | (SAVE / 8) << 15 | 21u << 10 | 20);
    me_emit_u32(m, t, 0xA94003E0u | (SAVE / 8 + 2) << 15 | 30u << 10 | 29);
    me_emit_u32(m, t, me_add_imm(31, 31, FRAME));
    me_emit_u32(m, t, 0xD65F03C0u);
}

/* func f<A, B, C>(_ a: @escaping @Sendable () async throws -> A,
 *     _ b: @escaping @Sendable () async throws -> B, _ c: @escaping @Sendable () async -> C,
 *     _ mode: Int, _ error: any Error) async throws -> (A, B)
 *   async let x = a(), y = b(), z = c()      z is never awaited
 * mode: 0 return (x, y), 1 throw error before any await, 2 await y first and x twice,
 * 3 catch the errors of both and throw the given one instead. */
static void emit_lets(AfModule *am, const char *name, bool main) {
    Ctx c = begin(am, name, true, 40);
    AfFunc *f = c.f;
    AfMem out[2] = {param(&c, 0, 1), param(&c, 1, 1)};
    AfMem ops[3] = {param(&c, 2, 2), param(&c, 4, 2), param(&c, 6, 2)};
    AfMem mode = af_incoming_slot(f, 0, 8), given = af_incoming_slot(f, 8, 8);
    AfMem error = slot(&c, 8), home = {0};
    if (main) home = hop_main(&c);
    AfAsyncLet lets[3];
    for (uint32_t i = 0; i < 3; ++i)
        af_async_let_begin(f, &lets[i], type_of(DYNAMIC, af_incoming_slot(f, 16 + 8 * i, 8)),
                           ops[i], i < 2, main ? &home : NULL);
    AfBlock thrown = af_block(f), other = af_block(f), swallow = af_block(f), both = af_block(f),
            failed = af_block(f);
    branch_if_equal(&c, mode, 1, thrown);
    branch_if_equal(&c, mode, 2, other);
    branch_if_equal(&c, mode, 3, swallow);
    for (int i = 0; i < 2; ++i) {
        af_async_let_get(f, &lets[i]);
        put(&c, 20, error);
        af_branch_zero(f, 20, true, false, failed);
    }
    af_place(f, both);
    call(&c, "_client_note");                       /* which executor is this? */
    for (int i = 0; i < 2; ++i) af_async_let_copy(f, &lets[i], out[i]);
    af_async_lets_finish(f, lets, 3);
    af_return(f);

    af_place(f, other);
    for (int i = 0; i < 3; ++i) {
        af_async_let_get(f, &lets[i == 0]);
        put(&c, 20, error);
        af_branch_zero(f, 20, true, false, failed);
    }
    af_jump(f, both);

    af_place(f, swallow);
    for (int i = 0; i < 4; ++i) {
        AfBlock fine = af_block(f);
        af_async_let_get(f, &lets[i & 1]);
        af_branch_zero(f, 20, true, true, fine);
        word(&c, me_mov_x(0, 20));
        call(&c, "_swift_errorRelease");
        af_place(f, fine);
    }
    af_place(f, thrown);
    retain_error(&c, given, error);
    af_place(f, failed);
    af_async_lets_finish(f, lets, 3);
    get(&c, 20, error);
    af_throw(f);
    finish(&c, name);
}

/* The child of emit_pair: { await clientPair(n) } with n captured in the parent's frame
 * and a direct (Int, String) result from swiftc's function. */
static void emit_pair_child(AfModule *am) {
    Ctx c = begin(am, "_ag_pair_child", true, 0);
    AfFunc *f = c.f;
    AfMem out = param(&c, 0, 1);
    AfMem n = slot(&c, 8);
    get(&c, 9, (AfMem){20, 16});
    put(&c, 9, n);
    AfCall callee;
    af_call_begin(f, &callee, (AfCallee){.kind = AF_CALLEE_SYMBOL, .symbol = "_client_pairTu",
                                         .results = AF_RESULTS(3, 0)});
    get(&c, 0, n);
    af_call_end(f, &callee);
    get(&c, 9, out);
    for (uint32_t i = 0; i < 3; ++i) put(&c, (int)i, (AfMem){9, 8 * i});
    af_return(f);
    finish(&c, "_ag_pair_child");
}

/* func f(_ n: Int) async -> (String, Int)
 *   async let (number, text) = clientPair(n)
 *   return (await text, await number) */
static void emit_pair(AfModule *am) {
    const char *name = "_ag_pair";
    Ctx c = begin(am, name, false, 0);
    AfFunc *f = c.f;
    AfMem n = param(&c, 0, 1), context = slot(&c, 32), op = slot(&c, 16), result = slot(&c, 24),
          meta = slot(&c, 8);
    CgAbiType parts[2] = {layouts[INT], layouts[STRING]};
    CgAbiLayout l;
    cg_abi_layout_tuple(parts, 2, &l);
    CgAbiType tuple = cg_abi_type_struct_val(&l);
    word(&c, me_movz_x(0, 0));                      /* metadata of (Int, String) */
    cg_emit_got_load_x(c.m, c.t, 1, "_$sSiN");
    cg_emit_got_load_x(c.m, c.t, 2, "_$sSSN");
    word(&c, me_movz_x(3, 0));
    word(&c, me_movz_x(4, 0));
    call(&c, "_swift_getTupleTypeMetadata2");
    put(&c, 0, meta);
    get(&c, 9, n);
    put(&c, 9, af_at(context, 16));
    me_emit_adr_sym(c.m, c.t, 9, "_ag_pair_childTu");
    put(&c, 9, op);
    af_address(c.m, c.t, 9, context);
    put(&c, 9, af_at(op, 8));
    AfAsyncLet let;
    af_async_let_begin(f, &let, (AfType){.abi = &tuple, .meta = {.kind = AF_META_MEM, .mem = meta}},
                       op, true, NULL);
    af_async_let_get(f, &let);                      /* text */
    af_async_let_get(f, &let);                      /* number */
    af_async_let_copy(f, &let, result);
    af_async_let_finish(f, &let);
    get(&c, 0, af_at(result, 8));
    get(&c, 1, af_at(result, 16));
    get(&c, 2, result);
    af_return(f);
    finish(&c, name);
}

/* func f<T: Sendable>(_ n: Int, _ make: (Int) -> @Sendable () async -> T,
 *                     _ sink: (T) -> Void) async
 *   for i in 0..<n { async let x = make(i)(); if i % 2 == 0 { sink(await x) } }
 *   async let last = make(n)()
 *   await withTaskGroup(of: T.self) { ... n children, each result to sink ... }
 *   sink(await last) */
static void emit_nested(AfModule *am, const char *name, Element e) {
    Ctx c = begin(am, name, false, 0);
    AfFunc *f = c.f;
    AfMem n = param(&c, 0, 1), make = param(&c, 1, 2), sink = param(&c, 3, 2), meta = param(&c, 5, 1),
          i = slot(&c, 8), op = slot(&c, 16), error = slot(&c, 8);
    AfType type = type_of(e, meta);
    AfAsyncLet let, last;
    AfBlock loop = af_block(f), done = af_block(f), skip = af_block(f);
    put(&c, 31, i);
    af_place(f, loop);
    get(&c, 9, i);
    get(&c, 10, n);
    word(&c, 0xEB0A013Fu);
    af_branch_cond(f, GE, done);
    get(&c, 0, i);
    call_closure(&c, make);
    put(&c, 0, op);
    put(&c, 1, af_at(op, 8));
    af_async_let_begin(f, &let, type, op, false, NULL);
    get(&c, 9, i);
    word(&c, 0x92400129u);                          /* and x9, x9, #1 */
    af_branch_zero(f, 9, true, false, skip);
    af_async_let_get(f, &let);
    value_address(&c, 0, type, let.value);
    call_closure(&c, sink);
    af_place(f, skip);
    af_async_let_finish(f, &let);
    get(&c, 0, af_at(op, 8));
    call(&c, "_swift_release");
    add_one(&c, i);
    af_jump(f, loop);

    af_place(f, done);
    get(&c, 0, n);
    call_closure(&c, make);
    put(&c, 0, op);
    put(&c, 1, af_at(op, 8));
    af_async_let_begin(f, &last, type, op, false, NULL);
    AfMem item = optional(&c, type);
    AfGroup g;
    AfBlock next = af_block(f), joined = af_block(f);
    af_group_begin(f, &g, AF_GROUP, type, NULL);
    spawn_all(&c, AF_GROUP, g.value, type.meta, make, n, false);
    af_place(f, next);
    af_group_each(f, &g, item, joined, error, joined);
    value_address(&c, 0, type, item);
    call_closure(&c, sink);
    destroy(&c, type, item);
    af_jump(f, next);
    af_place(f, joined);
    af_group_end(f, &g, error);
    free_optional(&c, type, item);
    af_async_let_get(f, &last);
    value_address(&c, 0, type, last.value);
    call_closure(&c, sink);
    af_async_let_finish(f, &last);
    get(&c, 0, af_at(op, 8));
    call(&c, "_swift_release");
    af_return(f);
    finish(&c, name);
}

static void emit_property(AfModule *am, const char *name, void (*op)(MeBuilder *, int, AfMem)) {
    MeBuilder *m = &am->mod->me;
    int t = am->text;
    me_align(m, t, 2);
    me_def_here(m, name, t, true, false, false);
    me_emit_u32(m, t, 0xA9BE7BFDu);                 /* stp x29, x30, [sp, #-32]! */
    me_emit_u32(m, t, me_add_imm(29, 31, 0));
    me_emit_u32(m, t, me_ldr_x_imm(9, 0, 0));
    me_emit_u32(m, t, me_str_x_imm(9, 31, 16));
    op(m, t, (AfMem){31, 16});
    me_emit_u32(m, t, 0xA8C27BFDu);                 /* ldp x29, x30, [sp], #32 */
    me_emit_u32(m, t, 0xD65F03C0u);
}

static void emit_object(const char *path, bool poison) {
    static CgModule mod;
    cg_mod_init(&mod, "group");
    AfModule am;
    af_module_init(&am, &mod);
    am.poison = poison;
    emit_collect(&am, "_ag_collect", AF_GROUP_THROWING, false, DYNAMIC);
    emit_collect(&am, "_ag_collect_plain", AF_GROUP, false, DYNAMIC);
    emit_collect(&am, "_ag_collect_main", AF_GROUP_THROWING, true, DYNAMIC);
    emit_collect(&am, "_ag_collect_plain_main", AF_GROUP, true, DYNAMIC);
    emit_collect(&am, "_ag_collect_string", AF_GROUP_THROWING, false, STRING);
    emit_collect(&am, "_ag_collect_int", AF_GROUP, false, INT);
    emit_collect(&am, "_ag_collect_big", AF_GROUP_THROWING, false, BIG);
    emit_collect(&am, "_ag_collect_void", AF_GROUP_THROWING, false, EMPTY);
    emit_discard(&am, "_ag_discard", AF_GROUP_THROWING_DISCARDING, false);
    emit_discard(&am, "_ag_discard_plain", AF_GROUP_DISCARDING, false);
    emit_discard(&am, "_ag_discard_main", AF_GROUP_THROWING_DISCARDING, true);
    emit_wait(&am, "_ag_wait", AF_GROUP_THROWING, DYNAMIC);
    emit_wait(&am, "_ag_wait_plain", AF_GROUP, DYNAMIC);
    emit_wait(&am, "_ag_wait_big", AF_GROUP_THROWING, BIG);
    emit_results(&am, "_ag_results", DYNAMIC);
    emit_results(&am, "_ag_results_big", BIG);
    emit_run(&am, "_ag_run", AF_GROUP_THROWING, false, DYNAMIC);
    emit_run(&am, "_ag_run_plain", AF_GROUP, false, DYNAMIC);
    emit_run(&am, "_ag_run_discard", AF_GROUP_THROWING_DISCARDING, false, DYNAMIC);
    emit_run(&am, "_ag_run_discard_plain", AF_GROUP_DISCARDING, false, DYNAMIC);
    emit_run(&am, "_ag_run_main", AF_GROUP_THROWING, true, DYNAMIC);
    emit_run(&am, "_ag_run_discard_big", AF_GROUP_THROWING_DISCARDING, false, BIG);
    emit_next(&am, "_ag_next", AF_GROUP_THROWING);
    emit_next(&am, "_ag_next_plain", AF_GROUP);
    emit_add(&am, "_ag_add", AF_GROUP_THROWING, false, false, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_unless", AF_GROUP_THROWING, true, false, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_plain", AF_GROUP, false, false, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_plain_unless", AF_GROUP, true, false, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_now", AF_GROUP_THROWING, false, true, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_plain_now_unless", AF_GROUP, true, true, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_discard", AF_GROUP_DISCARDING, false, false, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_discard_unless", AF_GROUP_THROWING_DISCARDING, true, false, false, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_high", AF_GROUP, false, false, true, AF_ISOLATION_CLOSURE);
    emit_add(&am, "_ag_add_actor", AF_GROUP, false, false, false, AF_ISOLATION_ACTOR);
    emit_add(&am, "_ag_add_actor_now", AF_GROUP, false, true, false, AF_ISOLATION_ACTOR);
    emit_add(&am, "_ag_add_executor", AF_GROUP_THROWING, false, false, false, AF_ISOLATION_EXECUTOR);
    emit_lets(&am, "_ag_lets", false);
    emit_lets(&am, "_ag_lets_main", true);
    emit_pair_child(&am);
    emit_pair(&am);
    emit_nested(&am, "_ag_nested", DYNAMIC);
    emit_nested(&am, "_ag_nested_string", STRING);
    emit_property(&am, "_ag_cancel_all", af_group_cancel_all);
    emit_property(&am, "_ag_is_empty", af_group_is_empty);
    emit_property(&am, "_ag_is_cancelled", af_group_is_cancelled);
    af_group_support(&am);
    af_module_finish(&am);
    if (!me_ok(&mod.me) || !cg_mod_write_obj(&mod, path, CG_PLAT_MACOS)) {
        fprintf(stderr, "%s: %s\n", path, me_ok(&mod.me) ? "cannot write" : me_error(&mod.me));
        abort();
    }
    af_module_free(&am);
    cg_mod_free(&mod);
}

/* ---- Refusals ---- */

typedef void (*Refused)(AfFunc *f);

static AfType int_type(void) { return type_of(INT, (AfMem){22, 0}); }

static void refuse_plain_fail(AfFunc *f) {
    AfGroup g;
    af_group_begin(f, &g, AF_GROUP, int_type(), NULL);
    af_group_fail(f, &g, af_slot(f, 8, 8));
}
static void refuse_discarding_next(AfFunc *f) {
    AfGroup g;
    af_group_begin(f, &g, AF_GROUP_DISCARDING, (AfType){0}, NULL);
    af_group_next(f, &g, af_slot(f, 16, 8));
}
static void refuse_plain_result(AfFunc *f) {
    AfGroup g;
    af_group_begin(f, &g, AF_GROUP, int_type(), NULL);
    af_group_next_result(f, &g, af_slot(f, 32, 8));
}
static void refuse_throwing_child(AfFunc *f) {
    AfGroup g;
    af_group_begin(f, &g, AF_GROUP, int_type(), NULL);
    af_group_add(af_builder(f), af_text(f), AF_GROUP, g.value, g.element.meta,
                 &(AfGroupTask){.operation = af_slot(f, 16, 8), .throws = true,
                                .scratch = af_slot(f, AF_GROUP_SCRATCH, 8)});
}
static void refuse_volatile_operand(AfFunc *f) {
    af_group_cancel_all(af_builder(f), af_text(f), (AfMem){9, 0});
}
static void refuse_stack_slot(AfFunc *f) {
    AfGroup g;
    af_group_begin(f, &g, AF_GROUP, int_type(), &(AfMem){31, 0});
}
static void refuse_resilient(AfFunc *f) {
    static CgAbiType type;
    type = cg_abi_type_resilient();
    AfAsyncLet let;
    af_async_let_begin(f, &let, (AfType){.abi = &type, .meta = int_type().meta},
                       af_slot(f, 16, 8), true, NULL);
}
static void refuse_no_metadata(AfFunc *f) {
    AfAsyncLet let;
    af_async_let_begin(f, &let, (AfType){.abi = &layouts[INT]}, af_slot(f, 16, 8), true, NULL);
}
static void refuse_kind(AfFunc *f) {
    AfGroup g;
    af_group_begin(f, &g, (AfGroupKind)9, int_type(), NULL);
}

static void test_refusals(void) {
    static const Refused all[] = {
        refuse_plain_fail, refuse_discarding_next, refuse_plain_result, refuse_throwing_child,
        refuse_volatile_operand, refuse_stack_slot, refuse_resilient, refuse_no_metadata, refuse_kind,
    };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
        static CgModule mod;
        cg_mod_init(&mod, "refuse");
        AfModule am;
        af_module_init(&am, &mod);
        AfFunc *f = af_begin(&am, &(AfOptions){.symbol = "_f", .throws = true});
        assert(f && me_ok(&mod.me));
        all[i](f);
        if (me_ok(&mod.me)) {
            fprintf(stderr, "refusal %zu was accepted\n", i);
            abort();
        }
        assert(me_error(&mod.me)[0]);
        assert(!af_end(f));
        af_module_free(&am);
        cg_mod_free(&mod);
    }
}

/* ---- Client ---- */

static const char *const client[] = {
    "import Foundation\n"
    "import Synchronization\n"
    "\n"
    "// Support: everything a child returns, throws or captures holds a Token, so a value\n"
    "// that is dropped or released twice shows up in the count or as a crash.\n"
    "\n"
    "let live = Atomic<Int>(0)\n"
    "let cancelled = Atomic<Int>(0)\n"
    "let completed = Atomic<Int>(0)\n"
    "let checks = Atomic<Int>(0)\n"
    "\n"
    "final class Token: Sendable {\n"
    "    let id: Int\n"
    "    init(_ id: Int) { self.id = id; live.add(1, ordering: .relaxed) }\n"
    "    deinit { live.subtract(1, ordering: .relaxed) }\n"
    "}\n"
    "struct Failure: Error { let token: Token; init(_ id: Int) { token = Token(id) } }\n"
    "public struct Big: Sendable {\n"
    "    var a, b, c, d, e, f, g, h: Int\n"
    "    var text: String\n"
    "}\n"
    "enum Mixed: Sendable { case token(Token), number(Int), none }\n"
    "final class Log: Sendable {\n"
    "    let items = Mutex<[Int]>([])\n"
    "    func add(_ x: Int) { items.withLock { $0.append(x) } }\n"
    "    var all: [Int] { items.withLock { $0 } }\n"
    "}\n"
    "\n"
    "func check(_ ok: Bool, _ what: @autoclosure () -> String, line: Int = #line) {\n"
    "    checks.add(1, ordering: .relaxed)\n"
    "    if !ok { print(\"line \\(line): \\(what())\"); exit(1) }\n"
    "}\n"
    "func onMain() -> Bool { pthread_main_np() != 0 }\n"
    "func pause(_ n: Int) async { for _ in 0..<n { await Task.yield() } }\n"
    "func untilCancelled() async {\n"
    "    try? await Task.sleep(for: .seconds(15))\n"
    "    if Task.isCancelled { cancelled.add(1, ordering: .relaxed) }\n"
    "}\n"
    "/// Children are joined before a scope ends, but the runtime frees them a little later.\n"
    "func settle(_ what: String, line: Int = #line) async {\n"
    "    for _ in 0..<2000 where live.load(ordering: .relaxed) != 0 { try? await Task.sleep(for: .milliseconds(1)) }\n"
    "    check(live.load(ordering: .relaxed) == 0, \"\\(what): \\(live.load(ordering: .relaxed)) tokens left\", line: line)\n"
    "}\n"
    "func outcome(_ body: () async throws -> String) async -> String {\n"
    "    cancelled.store(0, ordering: .relaxed)\n"
    "    completed.store(0, ordering: .relaxed)\n"
    "    var text: String\n"
    "    do { text = try await body() }\n"
    "    catch let e as Failure { text = \"error \\(e.token.id)\" }\n"
    "    catch { text = \"\\(error)\" }\n"
    "    return text + \" cancelled \\(cancelled.load(ordering: .relaxed)) completed \\(completed.load(ordering: .relaxed))\"\n"
    "}\n",
    "// Functions under test.\n"
    "\n"
    "typealias Child<T> = @Sendable () async throws -> T\n"
    "typealias PlainChild<T> = @Sendable () async -> T\n"
    "typealias Throwing<T: Sendable> = ThrowingTaskGroup<T, any Error>\n"
    "\n"
    "@_silgen_name(\"ag_collect\") func agCollect<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async throws -> Int\n"
    "@_silgen_name(\"ag_collect_main\") func agCollectMain<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async throws -> Int\n"
    "@_silgen_name(\"ag_collect_string\") func agCollectString<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async throws -> Int\n"
    "@_silgen_name(\"ag_collect_big\") func agCollectBig<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async throws -> Int\n"
    "@_silgen_name(\"ag_collect_void\") func agCollectVoid<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async throws -> Int\n"
    "@_silgen_name(\"ag_collect_plain\") func agCollectPlain<T: Sendable>(_ n: Int, _ make: (Int) -> PlainChild<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async -> Int\n"
    "@_silgen_name(\"ag_collect_plain_main\") func agCollectPlainMain<T: Sendable>(_ n: Int, _ make: (Int) -> PlainChild<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async -> Int\n"
    "@_silgen_name(\"ag_collect_int\") func agCollectInt<T: Sendable>(_ n: Int, _ make: (Int) -> PlainChild<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async -> Int\n"
    "@_silgen_name(\"ag_discard\") func agDiscard(_ n: Int, _ make: (Int) -> Child<Void>, _ mode: Int, _ e: any Error) async throws -> Int\n"
    "@_silgen_name(\"ag_discard_main\") func agDiscardMain(_ n: Int, _ make: (Int) -> Child<Void>, _ mode: Int, _ e: any Error) async throws -> Int\n"
    "@_silgen_name(\"ag_discard_plain\") func agDiscardPlain(_ n: Int, _ make: (Int) -> PlainChild<Void>, _ mode: Int, _ e: any Error) async -> Int\n"
    "@_silgen_name(\"ag_wait\") func agWait<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ after: (Bool) -> Void) async throws\n"
    "@_silgen_name(\"ag_wait_big\") func agWaitBig<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ after: (Bool) -> Void) async throws\n"
    "@_silgen_name(\"ag_wait_plain\") func agWaitPlain<T: Sendable>(_ n: Int, _ make: (Int) -> PlainChild<T>, _ after: (Bool) -> Void) async\n"
    "@_silgen_name(\"ag_results\") func agResults<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (consuming Result<T, any Error>?) -> Bool) async\n"
    "@_silgen_name(\"ag_results_big\") func agResultsBig<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (consuming Result<T, any Error>?) -> Bool) async\n"
    "@_silgen_name(\"ag_run\") func agRun<T: Sendable, R>(_ body: (inout Throwing<T>) async throws -> R) async throws -> R\n"
    "@_silgen_name(\"ag_run_main\") func agRunMain<T: Sendable, R>(_ body: (inout Throwing<T>) async throws -> R) async throws -> R\n"
    "@_silgen_name(\"ag_run_plain\") func agRunPlain<T: Sendable, R>(_ body: (inout TaskGroup<T>) async -> R) async -> R\n"
    "@_silgen_name(\"ag_run_discard\") func agRunDiscard<R>(_ body: (inout ThrowingDiscardingTaskGroup<any Error>) async throws -> R) async throws -> R\n"
    "@_silgen_name(\"ag_run_discard_plain\") func agRunDiscardPlain<R>(_ body: (inout DiscardingTaskGroup) async -> R) async -> R\n"
    "@_silgen_name(\"ag_next\") func agNext<T: Sendable>(_ g: inout Throwing<T>) async throws -> T?\n"
    "@_silgen_name(\"ag_next_plain\") func agNextPlain<T: Sendable>(_ g: inout TaskGroup<T>) async -> T?\n"
    "@_silgen_name(\"ag_cancel_all\") func agCancelAll<T: Sendable>(_ g: inout Throwing<T>)\n"
    "@_silgen_name(\"ag_is_empty\") func agIsEmpty<T: Sendable>(_ g: inout Throwing<T>) -> Bool\n"
    "@_silgen_name(\"ag_is_cancelled\") func agIsCancelled<T: Sendable>(_ g: inout Throwing<T>) -> Bool\n"
    "\n"
    "typealias Op<T> = @isolated(any) () async throws -> T\n"
    "typealias PlainOp<T> = @isolated(any) () async -> T\n"
    "@discardableResult @_silgen_name(\"ag_add\") func agAdd<T: Sendable>(_ g: inout Throwing<T>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping Op<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_unless\") func agAddUnless<T: Sendable>(_ g: inout Throwing<T>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping Op<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_now\") func agAddNow<T: Sendable>(_ g: inout Throwing<T>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping Op<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_plain\") func agAddPlain<T: Sendable>(_ g: inout TaskGroup<T>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping PlainOp<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_plain_unless\") func agAddPlainUnless<T: Sendable>(_ g: inout TaskGroup<T>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping PlainOp<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_plain_now_unless\") func agAddPlainNowUnless<T: Sendable>(_ g: inout TaskGroup<T>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping PlainOp<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_high\") func agAddHigh<T: Sendable>(_ g: inout TaskGroup<T>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping PlainOp<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_actor\") func agAddActor<T: Sendable>(_ g: inout TaskGroup<T>, _ p: TaskPriority, _ a: (any Actor)?, _ x: (any TaskExecutor)?, _ op: sending @escaping PlainOp<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_actor_now\") func agAddActorNow<T: Sendable>(_ g: inout TaskGroup<T>, _ p: TaskPriority, _ a: (any Actor)?, _ x: (any TaskExecutor)?, _ op: sending @escaping PlainOp<T>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_executor\") func agAddExecutor<T: Sendable>(_ g: inout Throwing<T>, _ p: TaskPriority, _ e: UnownedSerialExecutor, _ x: (any TaskExecutor)?, _ op: sending @escaping Op<T>) -> Bool\n"
    "@_silgen_name(\"ag_run_discard_big\") func agRunDiscardBig<R>(_ body: (inout ThrowingDiscardingTaskGroup<any Error>) async throws -> R) async throws -> R\n"
    "@discardableResult @_silgen_name(\"ag_add_discard\") func agAddDiscard(_ g: inout DiscardingTaskGroup, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping PlainOp<Void>) -> Bool\n"
    "@discardableResult @_silgen_name(\"ag_add_discard_unless\") func agAddDiscardUnless(_ g: inout ThrowingDiscardingTaskGroup<any Error>, _ p: TaskPriority?, _ name: String?, _ x: (any TaskExecutor)?, _ op: sending @escaping Op<Void>) -> Bool\n"
    "\n"
    "@_silgen_name(\"ag_lets\") func agLets<A, B, C>(_ a: @escaping Child<A>, _ b: @escaping Child<B>, _ c: @escaping PlainChild<C>, _ mode: Int, _ e: any Error) async throws -> (A, B)\n"
    "@_silgen_name(\"ag_lets_main\") func agLetsMain<A, B, C>(_ a: @escaping Child<A>, _ b: @escaping Child<B>, _ c: @escaping PlainChild<C>, _ mode: Int, _ e: any Error) async throws -> (A, B)\n"
    "@_silgen_name(\"ag_pair\") func agPair(_ n: Int) async -> (String, Int)\n"
    "@_silgen_name(\"ag_nested\") func agNested<T: Sendable>(_ n: Int, _ make: (Int) -> PlainChild<T>, _ sink: (T) -> Void) async\n"
    "@_silgen_name(\"ag_nested_string\") func agNestedString<T: Sendable>(_ n: Int, _ make: (Int) -> PlainChild<T>, _ sink: (T) -> Void) async\n"
    "\n"
    "// Called by the functions under test.\n"
    "@_silgen_name(\"client_pair\") func clientPair(_ n: Int) async -> (Int, String) {\n"
    "    await pause(n % 5)\n"
    "    return (n * 2, \"a string that needs the heap, number \\(n)\")\n"
    "}\n"
    "let noted = Atomic<Int>(0)\n"
    "@_silgen_name(\"client_note\") func clientNote() { noted.store(onMain() ? 2 : 1, ordering: .relaxed) }\n"
    "\n"
    "// The same functions written in Swift.\n"
    "\n"
    "func refCollect<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ sink: (T) -> Void, _ mode: Int, _ e: any Error) async throws -> Int {\n"
    "    try await withThrowingTaskGroup(of: T.self) { group in\n"
    "        var count = 0\n"
    "        for i in 0..<n { group.addTask(operation: make(i)) }\n"
    "        loop: for try await x in group {\n"
    "            count += 1\n"
    "            sink(x)\n"
    "            switch mode {\n"
    "            case 1: break loop\n"
    "            case 2: return count + 100\n"
    "            case 3: throw e\n"
    "            case 4: group.cancelAll()\n"
    "            default: break\n"
    "            }\n"
    "        }\n"
    "        return count\n"
    "    }\n"
    "}\n"
    "func refDiscard(_ n: Int, _ make: (Int) -> Child<Void>, _ mode: Int, _ e: any Error) async throws -> Int {\n"
    "    try await withThrowingDiscardingTaskGroup { group in\n"
    "        for i in 0..<n { group.addTask(operation: make(i)) }\n"
    "        if mode == 3 { throw e }\n"
    "        if mode == 4 { group.cancelAll() }\n"
    "        return n\n"
    "    }\n"
    "}\n"
    "func refWait<T: Sendable>(_ n: Int, _ make: (Int) -> Child<T>, _ after: (Bool) -> Void) async throws {\n"
    "    try await withThrowingTaskGroup(of: T.self) { group in\n"
    "        for _ in 0..<2 {\n"
    "            for i in 0..<n { group.addTask(operation: make(i)) }\n"
    "            do { try await group.waitForAll() } catch { after(group.isEmpty); throw error }\n"
    "            after(group.isEmpty)\n"
    "        }\n"
    "    }\n"
    "}\n"
    "func refRun<T: Sendable, R>(_ body: (inout Throwing<T>) async throws -> R) async throws -> R {\n"
    "    try await withThrowingTaskGroup(of: T.self) { try await body(&$0) }\n"
    "}\n"
    "func refRunDiscard<R>(_ body: (inout ThrowingDiscardingTaskGroup<any Error>) async throws -> R) async throws -> R {\n"
    "    try await withThrowingDiscardingTaskGroup { try await body(&$0) }\n"
    "}\n"
    "func refLets<A, B, C>(_ a: @escaping Child<A>, _ b: @escaping Child<B>, _ c: @escaping PlainChild<C>, _ mode: Int, _ e: any Error) async throws -> (A, B) {\n"
    "    async let x = a(), y = b(), z = c()\n"
    "    switch mode {\n"
    "    case 1: throw e\n"
    "    case 2:\n"
    "        _ = try await y\n"
    "        _ = try await x\n"
    "        _ = try await x\n"
    "        return try await (x, y)\n"
    "    case 3:\n"
    "        _ = try? await x\n"
    "        _ = try? await y\n"
    "        throw e\n"
    "    default: return try await (x, y)\n"
    "    }\n"
    "}\n",
    "// Tests.\n"
    "\n"
    "typealias Collect<T> = (Int, (Int) -> Child<T>, (T) -> Void, Int, any Error) async throws -> Int\n"
    "\n"
    "func collect<T: Sendable>(_ name: String, _ f: Collect<T>, plain: Bool = false, main: Bool = false,\n"
    "                          _ value: @escaping @Sendable (Int) -> T, _ key: @escaping (T) -> Int) async {\n"
    "    let n = 12\n"
    "    // Every scenario has one possible outcome, whatever the order of the children.\n"
    "    func run(_ f: Collect<T>, _ scenario: Int, _ mode: Int, _ n: Int, main: Bool) async -> String {\n"
    "        await outcome {\n"
    "            var seen: [Int] = []\n"
    "            var wrong = false\n"
    "            let count = try await f(n, { i in\n"
    "                let token = Token(i)\n"
    "                return {\n"
    "                    defer { completed.add(1, ordering: .relaxed) }\n"
    "                    await pause(token.id % 4)\n"
    "                    if scenario == 1 {\n"
    "                        if i == 5 { throw Failure(5) }\n"
    "                        await untilCancelled()\n"
    "                    }\n"
    "                    if scenario == 2 && i != 0 { await untilCancelled() }\n"
    "                    if scenario == 3 && i != 0 { try? await Task.sleep(for: .milliseconds(3)) }\n"
    "                    return value(i)\n"
    "                }\n"
    "            }, { seen.append(key($0)); if main && !onMain() { wrong = true } }, mode, Failure(99))\n"
    "            check(!wrong, \"\\(name): the body left the main actor\")\n"
    "            return \"\\(count) \\(seen.sorted())\"\n"
    "        }\n"
    "    }\n"
    "    var scenarios = [(0, 0, n), (0, 0, 0), (0, 0, 1), (3, 1, n), (3, 2, n), (2, 4, n)]\n"
    "    if !plain { scenarios += [(1, 0, n), (2, 3, n)] }\n"
    "    for (scenario, mode, n) in scenarios {\n"
    "        let want = await run(refCollect, scenario, mode, n, main: false)\n"
    "        let got = await run(f, scenario, mode, n, main: main)\n"
    "        check(want == got, \"\\(name) \\(scenario) \\(mode) \\(n): \\(got), expected \\(want)\")\n"
    "    }\n"
    "    await settle(name)\n"
    "}\n"
    "\n"
    "func plain<T: Sendable>(_ f: @escaping (Int, (Int) -> PlainChild<T>, (T) -> Void, Int, any Error) async -> Int) -> Collect<T> {\n"
    "    { n, make, sink, mode, e in\n"
    "        await f(n, { i in let child = make(i); return { try! await child() } }, sink, mode, e)\n"
    "    }\n"
    "}\n"
    "func big(_ i: Int) -> Big { Big(a: i, b: 1, c: 2, d: 3, e: 4, f: 5, g: 6, h: i * 7, text: \"a long string for the heap \\(i)\") }\n"
    "func bigKey(_ x: Big) -> Int { x.a * 7 == x.h && x.g == 6 && x.text.hasSuffix(\" \\(x.a)\") ? x.a : -1 }\n"
    "func text(_ i: Int) -> String { \"a long string for the heap \\(i)\" }\n"
    "func textKey(_ x: String) -> Int { Int(x.split(separator: \" \").last!)! }\n"
    "\n"
    "func testCollect() async {\n"
    "    await collect(\"string\", agCollect, text, textKey)\n"
    "    await collect(\"static string\", agCollectString, text, textKey)\n"
    "    await collect(\"big\", agCollect, big, bigKey)\n"
    "    await collect(\"static big\", agCollectBig, big, bigKey)\n"
    "    await collect(\"int\", agCollect, { $0 }, { $0 })\n"
    "    await collect(\"token\", agCollect, { Token($0) }, { $0.id })\n"
    "}\n"
    "func testCollectTypes() async {\n"
    "    await collect(\"void\", agCollect, { _ in () }, { 1 })\n"
    "    await collect(\"static void\", agCollectVoid, { _ in () }, { 1 })\n"
    "    await collect(\"array\", agCollect, { [text($0), \"x\"] }, { textKey($0[0]) })\n"
    "    await collect(\"existential\", agCollect, { i -> any Sendable in i % 2 == 0 ? Token(i) : big(i) },\n"
    "                  { ($0 as? Token)?.id ?? bigKey($0 as! Big) })\n"
    "    await collect(\"url\", agCollect, { URL(string: \"https://example.com/\\($0)\")! }, { Int($0.lastPathComponent)! })\n"
    "    await collect(\"optional\", agCollect, { i -> Token? in i % 2 == 0 ? Token(i) : nil }, { $0?.id ?? -1 })\n"
    "    await collect(\"enum\", agCollect, { i -> Mixed in i % 3 == 0 ? .token(Token(i)) : i % 3 == 1 ? .number(i) : .none },\n"
    "                  { if case .token(let t) = $0 { t.id } else if case .number(let n) = $0 { n } else { -1 } })\n"
    "    await collect(\"tuple\", agCollect, { ($0, text($0), Token($0)) }, { $0.0 == $0.2.id ? textKey($0.1) : -1 })\n"
    "}\n"
    "func testCollectPlain() async {\n"
    "    await collect(\"plain string\", plain(agCollectPlain), plain: true, text, textKey)\n"
    "    await collect(\"plain big\", plain(agCollectPlain), plain: true, big, bigKey)\n"
    "    await collect(\"plain token\", plain(agCollectPlain), plain: true, { Token($0) }, { $0.id })\n"
    "    await collect(\"plain static int\", plain(agCollectInt), plain: true, { $0 }, { $0 })\n"
    "}\n"
    "func testMain() async {\n"
    "    await collect(\"main string\", agCollectMain, main: true, text, textKey)\n"
    "    await collect(\"main big\", agCollectMain, main: true, big, bigKey)\n"
    "    await collect(\"main plain\", plain(agCollectPlainMain), plain: true, main: true, text, textKey)\n"
    "    // Cancellation from outside reaches the children.\n"
    "    for f in [refCollect, agCollect, agCollectMain] as [@Sendable (Int, (Int) -> Child<Int>, (Int) -> Void, Int, any Error) async throws -> Int] {\n"
    "        let got = await outcome {\n"
    "            let task = Task { try await f(5, { i in { await untilCancelled(); return i } }, { _ in }, 0, Failure(1)) }\n"
    "            await pause(3)\n"
    "            task.cancel()\n"
    "            return \"\\(try await task.value)\"\n"
    "        }\n"
    "        check(got == \"5 cancelled 5 completed 0\", got)\n"
    "    }\n"
    "    await settle(\"cancel\")\n"
    "}\n"
    "\n"
    "typealias Discard = (Int, (Int) -> Child<Void>, Int, any Error) async throws -> Int\n",
    "func testDiscard() async {\n"
    "    let plain: Discard = { n, make, mode, e in\n"
    "        await agDiscardPlain(n, { i in let child = make(i); return { try! await child() } }, mode, e)\n"
    "    }\n"
    "    func run(_ f: Discard, _ scenario: Int, _ mode: Int, _ n: Int) async -> String {\n"
    "        await outcome {\n"
    "            let count = try await f(n, { i in\n"
    "                let token = Token(i)\n"
    "                return {\n"
    "                    defer { completed.add(1, ordering: .relaxed) }\n"
    "                    await pause(token.id % 3)\n"
    "                    if scenario == 1 && i == 4 { throw Failure(4) }\n"
    "                    if scenario != 0 { await untilCancelled() }\n"
    "                    if scenario == 3 { try? await Task { try await Task.sleep(for: .milliseconds(20)) }.value; throw Failure(7) }\n"
    "                }\n"
    "            }, mode, Failure(99))\n"
    "            return \"\\(count)\"\n"
    "        }\n"
    "    }\n"
    "    for (name, f, throwing) in [(\"throwing\", agDiscard, true), (\"main\", agDiscardMain, true), (\"plain\", plain, false)] as [(String, Discard, Bool)] {\n"
    "        var scenarios = [(0, 0, 9), (0, 0, 0), (2, 4, 9)]\n"
    "        if throwing { scenarios += [(1, 0, 9), (2, 3, 9), (0, 3, 0), (3, 3, 3), (3, 4, 3)] }\n"
    "        for (scenario, mode, n) in scenarios {\n"
    "            let want = await run(refDiscard, scenario, mode, n), got = await run(f, scenario, mode, n)\n"
    "            check(want == got, \"discard \\(name) \\(scenario) \\(mode) \\(n): \\(got), expected \\(want)\")\n"
    "        }\n"
    "    }\n"
    "    await settle(\"discard\")\n"
    "}\n"
    "\n"
    "typealias Wait<T> = (Int, (Int) -> Child<T>, (Bool) -> Void) async throws -> Void\n"
    "func wait<T: Sendable>(_ name: String, _ f: Wait<T>, throwing: Bool = true, _ value: @escaping @Sendable (Int) -> T) async {\n"
    "    func run(_ f: Wait<T>, _ fail: Bool, _ n: Int) async -> String {\n"
    "        var log: [String] = []\n"
    "        let end = await outcome {\n"
    "            try await f(n, { i in\n"
    "                let token = Token(i)\n"
    "                return {\n"
    "                    defer { completed.add(1, ordering: .relaxed) }\n"
    "                    await pause(token.id)\n"
    "                    if fail && i == 2 { throw Failure(2) }\n"
    "                    if fail && i == 4 { try? await Task.sleep(for: .milliseconds(20)); throw Failure(4) }\n"
    "                    return value(i)\n"
    "                }\n"
    "            }, { log.append(\"\\($0) \\(completed.load(ordering: .relaxed))\") })\n"
    "            return \"done\"\n"
    "        }\n"
    "        return \"\\(log) \\(end)\"\n"
    "    }\n"
    "    for (fail, n) in [(false, 0), (false, 8)] + (throwing ? [(true, 8)] : []) {\n"
    "        let want = await run(refWait, fail, n), got = await run(f, fail, n)\n"
    "        check(want == got, \"wait \\(name) \\(fail) \\(n): \\(got), expected \\(want)\")\n"
    "    }\n"
    "    await settle(name)\n"
    "}\n"
    "func testWait() async {\n"
    "    await wait(\"token\", agWait) { Token($0) }\n"
    "    await wait(\"big\", agWait, big)\n"
    "    await wait(\"static big\", agWaitBig, big)\n"
    "    await wait(\"void\", agWait) { _ in }\n"
    "    await wait(\"existential\", agWait) { i -> any Sendable in Token(i) }\n"
    "    let plain: Wait<String> = { n, make, after in\n"
    "        await agWaitPlain(n, { i in let child = make(i); return { try! await child() } }, after)\n"
    "    }\n"
    "    await wait(\"plain\", plain, throwing: false, text)\n"
    "}\n"
    "\n"
    "func testResults() async {\n"
    "    typealias Results<T> = (Int, (Int) -> Child<T>, (consuming Result<T, any Error>?) -> Bool) async -> Void\n"
    "    func run<T: Sendable>(_ name: String, _ f: Results<T>, _ value: @escaping @Sendable (Int) -> T, _ key: @escaping (T) -> Int) async {\n"
    "        var good: [Int] = [], bad: [Int] = [], ends = 0\n"
    "        await f(10, { i in\n"
    "            let token = Token(i)\n"
    "            return { await pause(i % 3); if i % 3 == 0 { throw Failure(token.id) }; return value(i) }\n"
    "        }, { result in\n"
    "            switch consume result {\n"
    "            case .success(let x)?: good.append(key(x)); return true\n"
    "            case .failure(let e)?: bad.append((e as! Failure).token.id); return true\n"
    "            case nil: ends += 1; return false\n"
    "            }\n"
    "        })\n"
    "        check(good.sorted() == [1, 2, 4, 5, 7, 8] && bad.sorted() == [0, 3, 6, 9] && ends == 1, \"\\(name) \\(good) \\(bad)\")\n"
    "        await settle(name)\n"
    "    }\n"
    "    await run(\"result token\", agResults, { Token($0) }, { $0.id })\n"
    "    await run(\"result string\", agResults, text, textKey)\n"
    "    await run(\"result big\", agResults, big, bigKey)\n"
    "    await run(\"result static big\", agResultsBig, big, bigKey)\n"
    "    await run(\"result url\", agResults, { URL(string: \"https://example.com/\\($0)\")! }, { Int($0.lastPathComponent)! })\n"
    "}\n"
    "\n"
    "func testRun() async {\n"
    "    typealias Run<T: Sendable, R> = ((inout Throwing<T>) async throws -> R) async throws -> R\n"
    "    func run<R>(_ f: Run<Token, R>, _ mode: Int, main: Bool = false, _ value: @escaping (Int) -> R, _ key: @escaping (R) -> Int) async -> String {\n"
    "        await outcome {\n"
    "            let kept = Token(1000)\n"
    "            let result = try await f { group in\n"
    "                var sum = kept.id\n"
    "                for i in 0..<8 {\n"
    "                    group.addTask {\n"
    "                        await pause(i % 3)\n"
    "                        if mode == 1 && i == 3 { throw Failure(3) }\n"
    "                        if mode != 0 && i != 0 { await untilCancelled() }\n"
    "                        return Token(i)\n"
    "                    }\n"
    "                }\n"
    "                while let x = try await group.next() {\n"
    "                    sum += x.id\n"
    "                    if mode == 2 { throw Failure(50) }\n"
    "                    if mode == 3 { group.cancelAll(); break }\n"
    "                }\n"
    "                return value(mode == 3 ? 1 : sum)\n"
    "            }\n"
    "            return \"\\(key(result))\"\n"
    "        }\n"
    "    }\n"
    "    for mode in 0..<4 {\n"
    "        let want = await run(refRun, mode, text, textKey)\n"
    "        for got in [await run(agRun, mode, text, textKey), await run(agRun, mode, big, bigKey),\n"
    "                    await run(agRunMain, mode, { Token($0) }, { $0.id }),\n"
    "                    await run(agRun, mode, { $0 as Any }, { $0 as! Int })] {\n"
    "            check(got == want, \"run \\(mode): \\(got), expected \\(want)\")\n"
    "        }\n"
    "    }\n"
    "    try! await agRun { (group: inout Throwing<Void>) in group.addTask { await pause(2) } }\n"
    "    let sum = await agRunPlain { (group: inout TaskGroup<Big>) in\n"
    "        for i in 0..<20 { group.addTask { await pause(i % 4); return big(i) } }\n"
    "        var sum = 0\n"
    "        for await x in group { sum += bigKey(x) }\n"
    "        return [sum]\n"
    "    }\n"
    "    check(sum == [190], \"\\(sum)\")\n"
    "\n"
    "    // Discarding groups. A late child error replaces a finished result.\n"
    "    func discard<R>(_ f: ((inout ThrowingDiscardingTaskGroup<any Error>) async throws -> R) async throws -> R, _ mode: Int, _ value: @escaping (Int) -> R, _ key: @escaping (R) -> Int) async -> String {\n"
    "        await outcome {\n"
    "            let result = try await f { group in\n"
    "                for i in 0..<6 {\n"
    "                    group.addTask {\n"
    "                        await pause(i % 3)\n"
    "                        if (mode == 1 || mode == 2) && i == 3 { throw Failure(3) }\n"
    "                        if mode != 0 { await untilCancelled() }\n"
    "                    }\n"
    "                }\n"
    "                if mode == 2 { while !group.isCancelled { await Task.yield() }; try? await Task.sleep(for: .milliseconds(5)); throw Failure(60) }\n"
    "                if mode == 3 { throw Failure(60) }\n"
    "                return value(7)\n"
    "            }\n"
    "            return \"\\(key(result))\"\n"
    "        }\n"
    "    }\n"
    "    for mode in 0..<4 {\n"
    "        let want = await discard(refRunDiscard, mode, { Token($0) }, { $0.id })\n"
    "        for got in [await discard(agRunDiscard, mode, { Token($0) }, { $0.id }), await discard(agRunDiscard, mode, big, bigKey),\n"
    "                    await discard(agRunDiscardBig, mode, big, bigKey)] {\n"
    "            check(got == want, \"run discard \\(mode): \\(got), expected \\(want)\")\n"
    "        }\n"
    "    }\n"
    "    let log = Log()\n"
    "    let r = await agRunDiscardPlain { group in\n"
    "        for i in 0..<50 { group.addTask { await pause(i % 3); log.add(i) } }\n"
    "        return text(3)\n"
    "    }\n"
    "    check(r == text(3) && log.all.sorted() == Array(0..<50), \"discarding body\")\n"
    "    await settle(\"run\")\n"
    "}\n"
    "\n"
    "func testForeign() async throws {\n"
    "    // Groups made by swiftc, used by our code.\n"
    "    let sum = try await withThrowingTaskGroup(of: Big.self) { group in\n"
    "        check(agIsEmpty(&group) && !agIsCancelled(&group), \"fresh group\")\n"
    "        for i in 0..<10 { group.addTask { await pause(i % 3); return big(i) } }\n"
    "        check(!agIsEmpty(&group), \"filled group\")\n"
    "        var sum = 0\n"
    "        while let x = try await agNext(&group) { sum += bigKey(x) }\n"
    "        check(agIsEmpty(&group), \"drained group\")\n"
    "        agCancelAll(&group)\n"
    "        check(agIsCancelled(&group) && group.isCancelled, \"cancelled group\")\n"
    "        check(!agAddUnless(&group, nil, nil, nil) { big(1) } && agIsEmpty(&group), \"added to a cancelled group\")\n"
    "        return sum\n"
    "    }\n"
    "    check(sum == 45, \"\\(sum)\")\n"
    "    let got = await outcome {\n"
    "        try await withThrowingTaskGroup(of: Token.self) { group in\n"
    "            group.addTask { throw Failure(8) }\n"
    "            return \"\\(try await agNext(&group)!.id)\"\n"
    "        }\n"
    "    }\n"
    "    check(got.hasPrefix(\"error 8\"), got)\n"
    "    let plain = await withTaskGroup(of: Token.self) { group in\n"
    "        for i in 0..<10 { group.addTask { await pause(i % 3); return Token(i) } }\n"
    "        var sum = 0\n"
    "        while let x = await agNextPlain(&group) { sum += x.id }\n"
    "        return sum\n"
    "    }\n"
    "    check(plain == 45, \"\\(plain)\")\n"
    "    await settle(\"foreign\")\n"
    "}\n"
    "\n"
    "final class Pool: TaskExecutor {\n"
    "    let queue = DispatchQueue(label: \"pool\")\n"
    "    let jobs = Atomic<Int>(0)\n"
    "    let token = Token(-1)\n"
    "    func enqueue(_ job: consuming ExecutorJob) {\n"
    "        let job = UnownedJob(job)\n"
    "        jobs.add(1, ordering: .relaxed)\n"
    "        let me = asUnownedTaskExecutor()\n"
    "        queue.async { job.runSynchronously(on: me) }\n"
    "    }\n"
    "}\n"
    "actor Counter {\n"
    "    var n = 0\n"
    "    func bump() { n += 1 }\n"
    "}\n"
    "@MainActor var mainState = 0\n",
    "/* An actor that counts the jobs its executor is given. */\n"
    "final class Counted: SerialExecutor {\n"
    "    let queue = DispatchQueue(label: \"counted\"), jobs = Atomic<Int>(0)\n"
    "    func enqueue(_ job: consuming ExecutorJob) {\n"
    "        let job = UnownedJob(job), me = asUnownedSerialExecutor()\n"
    "        jobs.add(1, ordering: .relaxed)\n"
    "        queue.async { job.runSynchronously(on: me) }\n"
    "    }\n"
    "}\n"
    "actor Own {\n"
    "    nonisolated let executor = Counted()\n"
    "    nonisolated var unownedExecutor: UnownedSerialExecutor { executor.asUnownedSerialExecutor() }\n"
    "    func now(_ kept: Token) async {\n"
    "        let before = executor.jobs.load(ordering: .relaxed), log = Log()\n"
    "        await withTaskGroup(of: Int.self) { group in\n"
    "            agAddActorNow(&group, .high, self, nil) { log.add(kept.id); return 1 }\n"
    "            check(executor.jobs.load(ordering: .relaxed) == before, \"immediate child was enqueued\")\n"
    "            for await x in group { check(x == 1, \"\\(x)\") }\n"
    "            check(log.all == [kept.id], \"immediate child\")\n"
    "        }\n"
    "    }\n"
    "}\n"
    "func testIsolation() async throws {\n"
    "    let own = Own()\n"
    "    func jobs() -> Int { own.executor.jobs.load(ordering: .relaxed) }\n"
    "    for round in 0..<50 {\n"
    "        let kept = Token(round), before = jobs()\n"
    "        let sum = await withTaskGroup(of: Int.self) { group in\n"
    "            agAddActor(&group, .high, own, nil) { check(Task.basePriority == .high, \"priority\"); return kept.id }\n"
    "            agAddActor(&group, .low, nil, nil) { check(Task.basePriority == .low, \"priority\"); await pause(2); return 1 }\n"
    "            agAddActorNow(&group, .low, own, nil) { check(Task.basePriority == .low, \"priority\"); return 2 }\n"
    "            agAddActorNow(&group, .high, nil, nil) { check(Task.basePriority == .high, \"priority\"); return 4 }\n"
    "            var sum = 0\n"
    "            for await x in group { sum += x }\n"
    "            return sum\n"
    "        }\n"
    "        check(sum == kept.id + 7 && jobs() == before + 2, \"\\(sum) \\(jobs() - before)\")\n"
    "        let got = await outcome {\n"
    "            try await withThrowingTaskGroup(of: Int.self) { group in\n"
    "                agAddExecutor(&group, .high, own.unownedExecutor, nil) { check(Task.basePriority == .high, \"priority\"); throw Failure(kept.id) }\n"
    "                return \"\\(try await group.next()!)\"\n"
    "            }\n"
    "        }\n"
    "        check(got.hasPrefix(\"error \\(round)\") && jobs() == before + 3, \"\\(got) \\(jobs() - before)\")\n"
    "        await own.now(kept)\n"
    "    }\n"
    "    await settle(\"isolation\")\n"
    "}\n"
    "func testAdd() async throws {\n"
    "    let pool = Pool()\n"
    "    let counter = Counter()\n"
    "    for round in 0..<20 {\n"
    "        let kept = Token(round)\n"
    "        let names = try await withThrowingTaskGroup(of: String.self) { group in\n"
    "            agAdd(&group, nil, nil, nil) { \"\\(Task.name ?? \"none\") \\(kept.id)\" }\n"
    "            agAdd(&group, .high, \"short\", nil) { check(Task.basePriority == .high, \"priority\"); return Task.name ?? \"none\" }\n"
    "            agAdd(&group, .low, \"a name that does not fit into a small string\", nil) { check(Task.basePriority == .low, \"priority\"); await pause(2); return Task.name ?? \"none\" }\n"
    "            agAdd(&group, nil, \"pool\", pool) {\n"
    "                func here() { dispatchPrecondition(condition: .onQueue(pool.queue)) }\n"
    "                here(); await Task.yield(); here()\n"
    "                return Task.name ?? \"none\"\n"
    "            }\n"
    "            let isolated: @MainActor @Sendable () async -> String = {\n"
    "                check(onMain(), \"main child\"); mainState += 1; await Task.yield(); check(onMain(), \"main child\")\n"
    "                return \"main \\(kept.id)\"\n"
    "            }\n"
    "            agAdd(&group, nil, \"main\", nil, isolated)\n"
    "            var all: [String] = []\n"
    "            for try await x in group { all.append(x) }\n"
    "            return all.sorted()\n"
    "        }\n"
    "        check(names == [\"a name that does not fit into a small string\", \"main \\(round)\", \"none \\(round)\", \"pool\", \"short\"], \"\\(names)\")\n"
    "\n"
    "        // Nothing is added to a cancelled group and the operation is released.\n"
    "        let added = await withTaskGroup(of: Token.self) { group in\n"
    "            let first = agAddPlainUnless(&group, nil, \"x\", pool) { kept }\n"
    "            group.cancelAll()\n"
    "            let second = agAddPlainUnless(&group, .low, \"x\", pool) { check(false, \"ran\"); return kept }\n"
    "            let third = agAddPlainNowUnless(&group, .low, \"x\", nil) { check(false, \"ran\"); return kept }\n"
    "            let fourth = agAddPlain(&group, nil, nil, nil) { check(Task.isCancelled, \"cancelled child\"); return kept }\n"
    "            var count = 0\n"
    "            for await x in group { count += x === kept ? 1 : 100 }\n"
    "            return \"\\(first) \\(second) \\(third) \\(fourth) \\(count)\"\n"
    "        }\n"
    "        check(added == \"true false false true 2\", added)\n"
    "\n"
    "        // Immediate children run up to their first suspension.\n"
    "        let log = Log()\n"
    "        await withThrowingTaskGroup(of: Int.self) { group in\n"
    "            agAddNow(&group, nil, \"now\", nil) { log.add(1); await Task.yield(); return kept.id }\n"
    "            log.add(2)\n"
    "            agAddNow(&group, nil, nil, nil) { throw Failure(1) }\n"
    "            agAddNow(&group, nil, nil, nil) { @MainActor in check(onMain(), \"isolated immediate child\"); mainState += 1; return 0 }\n"
    "            check(log.all == [1, 2], \"\\(log.all)\")\n"
    "            var errors = 0\n"
    "            while let r = await group.nextResult() { if case .failure = r { errors += 1 } }\n"
    "            check(errors == 1, \"\\(errors)\")\n"
    "        }\n"
    "        await MainActor.run { }\n"
    "        await onMainActor(kept)\n"
    "\n"
    "        let done = Log()\n"
    "        await withDiscardingTaskGroup { group in\n"
    "            for i in 0..<5 { agAddDiscard(&group, nil, nil, i == 2 ? pool : nil) { await pause(i); await counter.bump(); done.add(kept.id) } }\n"
    "        }\n"
    "        check(done.all.count == 5, \"\\(done.all)\")\n"
    "        let got = await outcome {\n"
    "            try await withThrowingDiscardingTaskGroup { group in\n"
    "                let a = agAddDiscardUnless(&group, nil, nil, nil) { await untilCancelled() }\n"
    "                agAddDiscardUnless(&group, nil, nil, nil) { throw Failure(kept.id) }\n"
    "                return \"\\(a)\"\n"
    "            }\n"
    "        }\n"
    "        check(got == \"error \\(round) cancelled 1 completed 0\", got)\n"
    "        _ = await withTaskGroup(of: Void.self) { group in\n"
    "            agAddHigh(&group, nil, nil, nil) { check(Task.basePriority == .high, \"raw priority\"); _ = kept }\n"
    "        }\n"
    "    }\n"
    "    check(await counter.n == 100, \"counter\")\n"
    "    let state = await mainState\n"
    "    check(state == 60, \"main state \\(state)\")\n"
    "    check(pool.jobs.load(ordering: .relaxed) >= 80, \"pool jobs\")\n"
    "    live.subtract(1, ordering: .relaxed)        // the pool's own token\n"
    "    await settle(\"add\")\n"
    "    live.add(1, ordering: .relaxed)\n"
    "}\n"
    "@MainActor func onMainActor(_ kept: Token) async {\n"
    "    await withTaskGroup(of: Int.self) { group in\n"
    "        let before = mainState\n"
    "        let isolated: @MainActor @Sendable () async -> Int = { mainState += 1; await Task.yield(); return kept.id }\n"
    "        agAddPlainNowUnless(&group, nil, nil, nil, isolated)\n"
    "        check(mainState == before + 1, \"immediate child on its own actor\")\n"
    "        for await x in group { check(x == kept.id, \"\\(x)\") }\n"
    "    }\n"
    "}\n",
    "func testLets() async {\n"
    "    typealias Lets<A, B, C> = (@escaping Child<A>, @escaping Child<B>, @escaping PlainChild<C>, Int, any Error) async throws -> (A, B)\n"
    "    func run<A, B, C>(_ f: Lets<A, B, C>, _ scenario: Int, _ mode: Int, _ a: @escaping @Sendable () -> A, _ b: @escaping @Sendable () -> B,\n"
    "                      _ c: @escaping @Sendable () -> C, _ show: (A, B) -> String) async -> String {\n"
    "        let log = Log()\n"
    "        let end = await outcome {\n"
    "            let captured = Token(5)\n"
    "            let (x, y) = try await f({\n"
    "                await pause(captured.id)\n"
    "                if scenario == 1 { throw Failure(1) }\n"
    "                if mode == 1 { await untilCancelled(); log.add(1) }\n"
    "                return a()\n"
    "            }, {\n"
    "                if scenario == 2 { await pause(3); throw Failure(2) }\n"
    "                if mode == 1 { await untilCancelled(); log.add(2) }\n"
    "                return b()\n"
    "            }, {\n"
    "                await untilCancelled()\n"
    "                log.add(captured.id)\n"
    "                return c()\n"
    "            }, mode, Failure(99))\n"
    "            return show(x, y)\n"
    "        }\n"
    "        return \"\\(end) \\(log.all)\"\n"
    "    }\n"
    "    func all<A, B, C>(_ name: String, _ ref: Lets<A, B, C>, _ ours: Lets<A, B, C>, main: Bool, _ a: @escaping @Sendable () -> A,\n"
    "                      _ b: @escaping @Sendable () -> B, _ c: @escaping @Sendable () -> C, _ show: (A, B) -> String) async {\n"
    "        for (scenario, mode) in [(0, 0), (0, 1), (0, 2), (0, 3), (1, 0), (2, 0), (1, 2), (2, 2), (1, 3), (2, 3)] {\n"
    "            let want = await run(ref, scenario, mode, a, b, c, show)\n"
    "            noted.store(0, ordering: .relaxed)\n"
    "            let got = await run(ours, scenario, mode, a, b, c, show)\n"
    "            check(want == got, \"lets \\(name) \\(scenario) \\(mode): \\(got), expected \\(want)\")\n"
    "            let note = noted.load(ordering: .relaxed)\n"
    "            check(note == 0 || !main || note == 2, \"\\(name): left the main actor\")\n"
    "            check((note != 0) == (scenario == 0 && (mode == 0 || mode == 2)), \"\\(name): note \\(note)\")\n"
    "        }\n"
    "        await settle(name)\n"
    "    }\n"
    "    await all(\"mixed\", refLets, agLets, main: false, { big(4) }, { Token(6) }, { text(1) }) { \"\\(bigKey($0)) \\($1.id)\" }\n"
    "    await all(\"main\", refLets, agLetsMain, main: true, { text(4) }, { 3 }, { Token(1) }) { \"\\($0) \\($1)\" }\n"
    "    await all(\"odd\", refLets, agLets, main: false, { () }, { URL(string: \"https://example.com/1\")! }, { Token(1) as any Sendable }) { \"\\($0) \\($1)\" }\n"
    "    for i in 0..<100 {\n"
    "        let (s, n) = await agPair(i)\n"
    "        check(n == i * 2 && s == \"a string that needs the heap, number \\(i)\", \"\\(s) \\(n)\")\n"
    "    }\n"
    "}\n"
    "\n"
    "func testNested() async {\n"
    "    func run<T: Sendable>(_ f: (Int, (Int) -> PlainChild<T>, (T) -> Void) async -> Void, _ value: @escaping @Sendable (Int) -> T, _ key: @escaping (T) -> Int) async {\n"
    "        var seen: [Int] = []\n"
    "        await f(6, { i in let token = Token(i); return { await pause(i % 3); return value(token.id) } }, { seen.append(key($0)) })\n"
    "        check(Array(seen.prefix(3)) == [0, 2, 4] && seen.dropFirst(3).dropLast().sorted() == Array(0..<6) && seen.last == 6, \"\\(seen)\")\n"
    "    }\n"
    "    for _ in 0..<20 {\n"
    "        await run(agNested, text, textKey)\n"
    "        await run(agNestedString, text, textKey)\n"
    "        await run(agNested, big, bigKey)\n"
    "        await run(agNested, { Token($0) }, { $0.id })\n"
    "        await run(agNested, { i -> any Sendable in Token(i) }, { ($0 as! Token).id })\n"
    "    }\n"
    "    await settle(\"nested\")\n"
    "}\n"
    "\n"
    "func testStress() async {\n"
    "    await withTaskGroup(of: Void.self) { outer in\n"
    "        for lane in 0..<8 {\n"
    "            outer.addTask {\n"
    "                for round in 0..<60 {\n"
    "                    var sum = 0\n"
    "                    _ = try? await agCollect(10, { i in { await pause((i + round) % 4); return Token(i) } }, { sum += $0.id }, 0, Failure(0))\n"
    "                    check(sum == 45, \"stress \\(sum)\")\n"
    "                    do {\n"
    "                        _ = try await agCollect(10, { i in { await pause(i % 3); if i == round % 10 { throw Failure(i) }; return big(i) } }, { _ in }, 0, Failure(0))\n"
    "                        check(false, \"no error\")\n"
    "                    } catch { check((error as! Failure).token.id == round % 10, \"stress error\") }\n"
    "                    do {\n"
    "                        _ = try await agDiscard(10, { i in { await pause(i % 3); if i == round % 10 { throw Failure(i) } } }, round % 2 * 3, Failure(100))\n"
    "                        check(false, \"no error\")\n"
    "                    } catch { check([round % 10, 100].contains((error as! Failure).token.id), \"stress discard\") }\n"
    "                    let r = try? await agLets({ await pause(round % 3); return Token(lane) }, { big(round) }, { await pause(round % 5); return Token(1) }, round % 2 * 2, Failure(0))\n"
    "                    check(r?.0.id == lane && r.map { bigKey($0.1) } == round, \"stress lets\")\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    await settle(\"stress\")\n"
    "}\n"
    "\n"
    "@main struct Client {\n"
    "    static func main() async throws {\n"
    "        let parts: [(String, () async throws -> Void)] = [\n"
    "            (\"collect\", testCollect), (\"types\", testCollectTypes), (\"plain\", testCollectPlain), (\"main\", testMain),\n"
    "            (\"discard\", testDiscard), (\"wait\", testWait), (\"results\", testResults), (\"run\", testRun),\n"
    "            (\"foreign\", testForeign), (\"add\", testAdd), (\"isolation\", testIsolation), (\"lets\", testLets), (\"nested\", testNested), (\"stress\", testStress),\n"
    "        ]\n"
    "        let wanted = CommandLine.arguments.dropFirst().first ?? \"all\"\n"
    "        if wanted == \"list\" { print(parts.map(\\.0).joined(separator: \" \")); return }\n"
    "        for (name, body) in parts where wanted == \"all\" || wanted == name {\n"
    "            try await body()\n"
    "            print(\"\\(name): \\(checks.exchange(0, ordering: .relaxed)) checks passed\")\n"
    "        }\n"
    "    }\n"
    "}\n",
};

/* ---- Driver ---- */

static void write_client(const char *path) {
    FILE *file = fopen(path, "w");
    assert(file);
    for (size_t i = 0; i < sizeof(client) / sizeof(client[0]); ++i)
        assert(fputs(client[i], file) >= 0 && fputc('\n', file) != EOF);
    assert(!fclose(file));
}

static void run(const char *command) {
    int status = system(command);
    if (status) {
        fprintf(stderr, "failed (%d): %s\n", status, command);
        exit(1);
    }
}

int main(int argc, char **argv) {
    make_layouts();
    test_refusals();
    bool emit_only = argc == 3 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "/tmp/async_group.XXXXXX";
    assert(chdir(emit_only ? argv[2] : mkdtemp(temp)) == 0);
    emit_object("group.o", false);
    emit_object("group_poison.o", true);
    write_client("client.swift");
    puts("emitted group.o and group_poison.o");
    if (emit_only) return 0;
    run("for o in Onone O; do "
        "swiftc -swift-version 6 -suppress-warnings -target arm64-apple-macos26.0 -parse-as-library -module-name client "
        "-$o client.swift group.o -o plain_$o || touch bad & "
        "swiftc -swift-version 6 -suppress-warnings -target arm64-apple-macos26.0 -parse-as-library -module-name client "
        "-$o client.swift group_poison.o -o poison_$o || touch bad & "
        "done; wait; test ! -e bad");
    run("for p in $(./plain_O list); do for b in plain_Onone plain_O poison_Onone poison_O; do "
        "perl -e 'alarm 20; exec @ARGV' ./$b $p > $b.$p.log 2>&1 || "
        "{ echo \"$b $p\"; cat $b.$p.log; touch bad; } & done; wait; done; test ! -e bad");
    run("for b in plain_Onone poison_O; do MallocStackLogging=lite perl -e 'alarm 60; exec @ARGV' "
        "leaks -quiet -atExit -- ./$b all > $b.leaks 2>&1 || touch bad & done; wait; "
        "grep -h 'leaks for' *.leaks; test ! -e bad || { cat *.leaks; exit 1; }");
    run("cat poison_O.*.log");
    assert(!chdir("/"));
    char command[64];
    snprintf(command, sizeof(command), "rm -rf %s", temp);
    run(command);
    return 0;
}
