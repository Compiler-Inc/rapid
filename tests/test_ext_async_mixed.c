#include "../compiler/async_actor.h"
#include "../compiler/async_completion.h"
#include "../compiler/async_group.h"
#include "../compiler/async_sequence.h"
#include <sys/wait.h>
#include <unistd.h>

/* All async pieces in one function: an actor-isolated function with an async let, a
 * throwing group whose children are our own closures, a loop over the group and one over a
 * stream, and a completion handler, with an error path out of each. A Swift function of the
 * same shape is the reference. */

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static const CgAbiType int_abi = { .kind = CG_ABI_INT }, string_abi = { .kind = CG_ABI_STRING },
                       object_abi = { .kind = CG_ABI_CLASS };

static AfSlotType integer(void) {
    return (AfSlotType){ .type = { &int_abi, { .kind = AF_META_SYMBOL, .symbol = "_$sSiN" } } };
}
static AfSlotType string(void) {
    return (AfSlotType){ .type = { &string_abi, { .kind = AF_META_SYMBOL, .symbol = "_$sSSN" } } };
}
static AfSlotType object(void) { return (AfSlotType){ .type = { .abi = &object_abi } }; }
static AfSlotType by_address(AfSlotType s) { s.indirect = true; return s; }

static AfPlan plan(MeBuilder *m, AfSignature s) {
    AfPlan p;
    CHECK(af_plan(m, &s, &p) || (fprintf(stderr, "%s\n", me_error(m)), 0));
    return p;
}

static AfCallee symbol(const char *name) { return (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = name }; }

/* A closure () async [throws] -> T in the most general convention that calls target with
 * its captures. */
static void closure(AfModule *a, AfBox *box, const char *name, const char *target, AfSlotType result,
                    bool throws, const AfSlotType *captured, int count) {
    MeBuilder *m = &a->mod->me;
    AfCapture captures[4];
    AfSource sources[4];
    char box_name[64];
    for (int i = 0; i < count; ++i) {
        captures[i] = (AfCapture){ .type = captured[i].type };
        sources[i] = (AfSource){ .kind = AF_SOURCE_CAPTURE, .index = i };
    }
    snprintf(box_name, sizeof(box_name), "%s_box", name);
    CHECK(af_box_define(a, box, box_name, captures, count));
    AfSlotType general = by_address(result);
    AfErrorMode error = throws ? AF_ANY_ERROR : AF_NO_ERROR;
    AfPlan outer = plan(m, (AfSignature){ .results = &general, .nresults = 1, .error = error, .context = true });
    AfPlan inner = plan(m, (AfSignature){ .results = &result, .nresults = 1, .params = captured, .nparams = count, .error = error });
    CHECK(af_thunk(a, &(AfThunk){ .symbol = name, .outer = &outer, .inner = &inner, .box = box,
                                  .callee = symbol(target), .params = sources }));
    af_plan_free(&outer);
    af_plan_free(&inner);
}

/* An async let only borrows its closure. */
static void finish_let(AfFunc *f, AfModule *a, const AfAsyncLet *let, AfMem context) {
    af_async_let_finish(f, let);
    af_load(&a->mod->me, a->text, 0, context, 8);
    me_emit_bl(&a->mod->me, a->text, "_swift_release");
}

/* func af_mixed(_ a: Act, _ n: Int, _ fail: Int, _ o: Obj, _ s: __owned AsyncStream<Int>) async throws -> Int */
static void emit(AfModule *a) {
    MeBuilder *m = &a->mod->me;
    AfBox lone_box, child_box;
    AfCompletion handler;
    AfSlotType one = integer(), child[] = { integer(), integer(), object() };
    closure(a, &lone_box, "_af_lone", "_cl_slowTu", integer(), false, &one, 1);
    closure(a, &child_box, "_af_child", "_cl_workTu", string(), true, child, 3);
    static const AfCArg args[] = { { AF_C_INTEGER, 8, true }, { AF_C_OBJECT, 0, false } };
    CHECK(af_completion_define(a, &handler, "_af_handler", args, 2, 2, NULL));

    AfSlotType params[] = { object(), integer(), integer(), object(), { .indirect = true, .owned = true } };
    AfPlan p = plan(m, (AfSignature){ .results = &one, .nresults = 1, .params = params, .nparams = 5, .error = AF_ANY_ERROR });
    AfSlotType noted[] = { object(), string() }, started[] = { integer(), integer(), integer() };
    AfPlan note = plan(m, (AfSignature){ .params = noted, .nparams = 2, .synchronous = true });
    AfPlan start = plan(m, (AfSignature){ .params = started, .nparams = 3, .synchronous = true });

    AfArgs in;
    AfFunc *f = af_enter_plan(a, &p, "_af_mixed", AF_PUBLIC, &in);
    int t = a->text;
    AfMem n = in.params[1].mem, stream = in.params[4].mem;
    AfMem total = af_slot(f, 8, 8), i = af_slot(f, 8, 8), error = af_slot(f, 8, 8), op = af_slot(f, 16, 8),
          context = af_slot(f, 8, 8), lone = af_slot(f, 8, 8), type = af_slot(f, 8, 8), table = af_slot(f, 8, 8);
    AfBlock fail_group = af_block(f), fail_stream = af_block(f), fail_let = af_block(f);
    af_store(m, t, 31, total, 8);
    af_store(m, t, 31, i, 8);
    AfStreamType streams = { .element = one.type.meta };
    af_stream_metadata(m, t, streams, AF_STREAM);
    af_store(m, t, 0, type, 8);
    AfMeta stream_type = { .kind = AF_META_MEM, .mem = type };
    af_witness_table(m, t, "_$sScSyxGScisMc", stream_type);
    af_store(m, t, 0, table, 8);

    AfIsoWhere where = {0};
    AfIsoScope self;
    af_iso_open(f, &where, &self, (AfIso){ .kind = AF_ISO_ACTOR, .value = in.params[0].mem, .default_actor = true }, false);
    af_iso_hop(f, &where, &self);

    /* async let late = cl_slow(n) */
    AfAsyncLet late;
    af_box_make(m, t, &lone_box, &in.params[1], lone);
    af_closure(m, t, "_af_loneTu", &lone, op);
    af_async_let_begin(f, &late, one.type, op, false, &self.executor);

    /* for i in 0..<n { group.addTask { try await cl_work(i, fail, o) } } */
    AfGroup g;
    af_group_begin(f, &g, AF_GROUP_THROWING, string().type, &self.executor);
    AfBlock add = af_block(f), added = af_block(f), each = af_block(f), joined = af_block(f);
    AfMem scratch = af_slot(f, AF_GROUP_SCRATCH, 8), kept = af_slot(f, 8, 8), thick = af_slot(f, 16, 8);
    af_place(f, add);
    af_load(m, t, 9, i, 8);
    af_load(m, t, 10, n, 8);
    me_emit_u32(m, t, 0xEB0A013Fu);             /* cmp x9, x10 */
    af_branch_cond(f, 10, added);               /* ge */
    af_copy_value(m, t, object().type, af_value(kept), in.params[3]);
    AfValue captures[] = { af_value(i), in.params[2], af_value(kept) };
    af_box_make(m, t, &child_box, captures, context);
    af_closure(m, t, "_af_childTu", &context, thick);
    af_group_add(m, t, g.kind, g.value, string().type.meta,
                 &(AfGroupTask){ .operation = thick, .throws = true, .scratch = scratch });
    af_load(m, t, 9, i, 8);
    me_emit_u32(m, t, me_add_imm(9, 9, 1));
    af_store(m, t, 9, i, 8);
    af_jump(f, add);
    af_place(f, added);

    /* for try await s in group { cl_note(a, s) } */
    AfMem item = af_slot(f, 16, 8);
    af_place(f, each);
    af_group_each(f, &g, item, joined, error, fail_group);
    AfValue noting[] = { in.params[0], af_value(item) };
    af_invoke(f, &note, symbol("_cl_note"), &(AfCallArgs){ .params = noting });
    af_destroy_value(m, t, string().type, af_value(item));
    af_jump(f, each);
    af_place(f, joined);
    af_group_end(f, &g, error);

    /* for await v in s { total += v } */
    AfForAwait loop = { .type = stream_type, .witness = { .kind = AF_META_MEM, .mem = table }, .sequence = stream,
                        .element = one.type, .has_executor = true, .executor = self.executor };
    af_for_await_begin(f, &loop);
    af_load(m, t, 9, loop.value, 8);
    af_load(m, t, 10, total, 8);
    me_emit_u32(m, t, 0x8B0A0129u);             /* add x9, x9, x10 */
    af_store(m, t, 9, total, 8);
    af_for_await_end(f, &loop);

    /* total += try await the completion handler */
    AfCompletionCall call;
    af_completion_begin(f, &handler, &call);
    AfMem block = af_slot(f, 8, 8);
    af_address(m, t, 9, call.block);
    af_store(m, t, 9, block, 8);
    AfValue starting[] = { in.params[1], in.params[2], af_value(block) };
    af_invoke(f, &start, symbol("_cl_start"), &(AfCallArgs){ .params = starting });
    af_completion_await(f, &handler, &call);
    af_load(m, t, 9, call.values, 8);
    af_load(m, t, 10, total, 8);
    me_emit_u32(m, t, 0x8B0A0129u);
    af_store(m, t, 9, total, 8);

    /* total += await late */
    af_async_let_get(f, &late);
    af_load(m, t, 9, late.value, 8);
    af_load(m, t, 10, total, 8);
    me_emit_u32(m, t, 0x8B0A0129u);
    af_store(m, t, 9, total, 8);
    finish_let(f, a, &late, lone);
    af_iso_left(&where);
    af_iso_hop(f, &where, &self);
    /* cl_note(a, "end") needs the actor again. */
    me_emit_mov_imm64(m, t, 9, 0x646e65);
    af_store(m, t, 9, item, 8);
    me_emit_mov_imm64(m, t, 9, 0xE300000000000000u);
    af_store(m, t, 9, af_at(item, 8), 8);
    af_invoke(f, &note, symbol("_cl_note"), &(AfCallArgs){ .params = noting });
    af_iso_close(f, &self);
    AfValue out = af_value(total);
    af_give(f, &p, &in, &out);

    af_place(f, fail_group);
    af_group_fail(f, &g, error);
    af_jump(f, fail_stream);
    af_place(f, fail_stream);
    af_destroy_value(m, t, (AfType){ .meta = stream_type }, af_value_at(stream));
    af_jump(f, fail_let);
    af_place(f, call.thrown);
    af_load(m, t, 9, call.error, 8);
    af_store(m, t, 9, error, 8);
    af_jump(f, fail_let);
    af_place(f, fail_let);
    finish_let(f, a, &late, lone);
    af_iso_close(f, &self);
    AfValue thrown = af_value(error);
    af_raise(f, &p, &in, &thrown);
    CHECK(af_end(f) || (fprintf(stderr, "%s\n", me_error(m)), 0));
    af_args_free(&in);
    af_plan_free(&p);
    af_plan_free(&note);
    af_plan_free(&start);
    af_box_free(&lone_box);
    af_box_free(&child_box);
    af_completion_free(&handler);
}

static const char client[] =
    "import Foundation\n"
    "nonisolated(unsafe) var alive = 0\nlet lock = NSLock()\n"
    "final class Obj: Sendable { let n: Int; init(_ n: Int) { self.n = n; lock.withLock { alive += 1 } }; deinit { lock.withLock { alive -= 1 } } }\n"
    "actor Act { var log: [String] = []; let o = Obj(0) }\n"
    "struct E: Error { let n: Int; let o = Obj(1) }\n"
    "func expect(_ ok: Bool, _ what: String, line: Int = #line) { if !ok { print(\"failed at line \\(line): \\(what)\"); exit(1) } }\n"
    "@_silgen_name(\"af_mixed\") func af_mixed(_ a: Act, _ n: Int, _ fail: Int, _ o: Obj, _ s: __owned AsyncStream<Int>) async throws -> Int\n"
    "@_silgen_name(\"cl_note\") func note(_ a: isolated Act, _ s: String) { a.assertIsolated(); a.preconditionIsolated(); a.log.append(s) }\n"
    "@_silgen_name(\"cl_slow\") func slow(_ n: Int) async -> Int { await Task.yield(); try? await Task.sleep(nanoseconds: 1000); return n * 1000 }\n"
    "@_silgen_name(\"cl_work\") func work(_ i: Int, _ fail: Int, _ o: Obj) async throws -> String {\n"
    "    if i % 2 == 0 { await Task.yield() }; if i == fail { throw E(n: i) }; return \"work item number \\(i) of \\(o.n)\" }\n"
    "typealias Done = @convention(block) (Int, NSError?) -> Void\n"
    "struct Box: @unchecked Sendable { let h: Done }\n"
    "@_silgen_name(\"cl_start\") func start(_ n: Int, _ fail: Int, _ h: @escaping Done) {\n"
    "    let b = Box(h: h), done: @Sendable () -> Void = { b.h(n * 7, fail == 100 ? NSError(domain: \"d\", code: 100) : nil) }\n"
    "    if n % 2 == 0 { done() } else { DispatchQueue.global().async(execute: done) } }\n"
    "func ref(_ a: isolated Act, _ n: Int, _ fail: Int, _ o: Obj, _ s: __owned AsyncStream<Int>) async throws -> Int {\n"
    "    async let late = slow(n)\n    var total = 0\n"
    "    try await withThrowingTaskGroup(of: String.self) { g in\n"
    "        for i in 0..<n { g.addTask { try await work(i, fail, o) } }\n"
    "        for try await s in g { note(a, s) } }\n"
    "    for await v in s { total += v }\n"
    "    total += try await withCheckedThrowingContinuation { (c: CheckedContinuation<Int, any Error>) in\n"
    "        start(n, fail) { v, e in if let e { c.resume(throwing: e) } else { c.resume(returning: v) } } }\n"
    "    total += await late; note(a, \"end\"); return total }\n"
    "func numbers(_ n: Int) -> AsyncStream<Int> { AsyncStream { c in\n"
    "    let o = Obj(n); c.onTermination = { _ in _ = o }\n"
    "    if n % 3 == 0 { for i in 0..<n { c.yield(i) }; c.finish() } else { Task { for i in 0..<n { c.yield(i); await Task.yield() }; c.finish() } } } }\n"
    "func outcome(_ f: (Act, Int, Int, Obj, __owned AsyncStream<Int>) async throws -> Int, _ n: Int, _ fail: Int) async -> String {\n"
    "    let a = Act()\n"
    "    do { let t = try await f(a, n, fail, Obj(n), numbers(n)); return \"\\(t) \\(await a.log.sorted()) \\(await a.log.last!)\" }\n"
    "    catch let e as E { return \"E \\(e.n)\" } catch { return \"\\((error as NSError).domain) \\((error as NSError).code) \\(await a.log.sorted())\" } }\n"
    "func other(_ a: Act, _ n: Int, _ f: Int, _ o: Obj, _ s: __owned AsyncStream<Int>) async throws -> Int { try await ref(a, n, f, o, s) }\n"
    "@main struct Main { static func main() async {\n"
    "    for n in 0..<25 { for fail in [-1, 100, 0, n / 2, n - 1] {\n"
    "        let got = await outcome(af_mixed, n, fail), want = await outcome(other, n, fail)\n"
    "        expect(got == want, \"n \\(n), fail \\(fail): got \\(got), want \\(want)\") } }\n"
    "    await withTaskGroup(of: Void.self) { g in for n in 0..<200 { g.addTask {\n"
    "        let fail = n % 4 == 0 ? n % 9 : -1, got = await outcome(af_mixed, n % 11, fail), want = await outcome(other, n % 11, fail)\n"
    "        expect(got == want, \"parallel \\(n): got \\(got), want \\(want)\") } } }\n"
    /* Cancelled at any moment: the stream ends early, everything else still completes. */
    "    for n in 0..<200 { let t = Task { await outcome(af_mixed, n % 7, n % 5 == 0 ? 2 : -1) }\n"
    "        if n % 3 != 0 { for _ in 0..<(n % 13) { await Task.yield() } }; t.cancel(); let r = await t.value\n"
    "        expect(n % 5 == 0 && n % 7 > 2 ? r == \"E 2\" : r.hasSuffix(\"] end\"), \"cancelled \\(n): \\(r)\") }\n"
    "    for _ in 0..<2000 where lock.withLock({ alive }) != 0 { try? await Task.sleep(nanoseconds: 1_000_000) }\n"
    "    expect(lock.withLock { alive } == 0, \"\\(alive) objects left\")\n"
    "    print(\"client passed\")\n} }\n";

static void write_object(bool poison, const char *path) {
    CgModule *mod = malloc(sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Native");
    AfModule a;
    af_module_init(&a, mod);
    a.poison = poison;
    emit(&a);
    af_task_support(&a);
    af_group_support(&a);
    af_module_finish(&a);
    if (!me_ok(&mod->me)) fprintf(stderr, "%s\n", me_error(&mod->me));
    CHECK(me_ok(&mod->me) && cg_mod_write_obj(mod, path, CG_PLAT_MACOS));
    af_module_free(&a);
    cg_mod_free(mod);
    free(mod);
}

static void shell(const char *command) {
    if (system(command) == 0) return;
    fprintf(stderr, "failed: %s\n", command);
    system("grep -E 'error:|failed|Fatal|leaks for|^Undef|^  \"' log | head -8 1>&2");
    exit(1);
}

int main(int argc, char **argv) {
    bool emit_only = argc > 1 && !strcmp(argv[1], "--emit-only");
    char dir[] = "async_mixed.XXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    write_object(false, "plain.o");
    write_object(true, "poison.o");
    FILE *out = fopen("Client.swift", "w");
    CHECK(out && fputs(client, out) >= 0 && !fclose(out));
    if (emit_only) { puts(dir); return 0; }
    static const char *const levels[] = { "-Onone", "-O" };
    pid_t pids[2];
    for (int i = 0; i < 2; ++i) {
        pids[i] = fork();
        CHECK(pids[i] >= 0);
        if (pids[i]) continue;
        char command[512], name[8] = { 'd', (char)('0' + i) };
        snprintf(command, sizeof(command), "mkdir %s", name);
        CHECK(!system(command) && !chdir(name));
        snprintf(command, sizeof(command), "swiftc -swift-version 6 -parse-as-library %s -c ../Client.swift -o client.o > log 2>&1", levels[i]);
        shell(command);
        for (int j = 0; j < 2; ++j) {
            snprintf(command, sizeof(command), "swiftc client.o ../%s.o %s -o run > log 2>&1", j ? "poison" : "plain",
                     j ? "-Xlinker -dead_strip" : "");
            shell(command);
            shell("perl -e 'alarm 60; exec @ARGV' leaks -quiet -atExit -- ./run > log 2>&1; "
                  "r=$?; [ $r = 0 ] || echo failed with status $r >> log; "
                  "grep -q 'client passed' log && grep -q ' 0 leaks for 0 total leaked bytes' log");
        }
        printf("mixed %s: passed, plain and poisoned, 0 leaks\n", levels[i]);
        fflush(NULL);
        _exit(0);
    }
    int failed = 0;
    for (int i = 0; i < 2; ++i) {
        int status;
        CHECK(waitpid(pids[i], &status, 0) == pids[i]);
        failed += status != 0;
    }
    CHECK(!chdir(".."));
    if (!failed) {
        char command[64];
        snprintf(command, sizeof(command), "rm -rf %s", dir);
        shell(command);
    }
    puts(failed ? "async mixed test FAILED" : "async mixed test passed");
    return failed != 0;
}
