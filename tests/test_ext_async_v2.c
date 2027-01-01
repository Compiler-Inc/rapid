#include "codegen_async.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Groups fixtures. */

static void emit_groups(CgaContext *ctx, FILE *swift) {
    assert(!cga_emit_with_task_group(ctx, "", false));
    assert(cga_emit_with_task_group(ctx, "_cgsGroup", false));
    assert(cga_emit_with_task_group(ctx, "_cgsTryGroup", true));
    assert(!cga_emit_with_task_group(ctx, "_cgsGroup", false));
    fputs(
        "\n"
        "@_silgen_name(\"cgsGroup\")\n"
        "func cgsGroup<T: Sendable>(_ count: Int, _ operation: @escaping @Sendable (Int) async -> T) async -> [T]\n"
        "@_silgen_name(\"cgsTryGroup\")\n"
        "func cgsTryGroup<T: Sendable>(_ count: Int, _ operation: @escaping @Sendable (Int) async throws -> T) async throws -> [T]\n"
        "\n"
        "private final class CgsGroupItem: Sendable {\n"
        "    let id: Int\n"
        "    init(_ id: Int) { self.id = id }\n"
        "}\n"
        "\n"
        "private struct CgsGroupValue: Sendable {\n"
        "    let item: CgsGroupItem\n"
        "    let name: String\n"
        "    let ids: [Int]\n"
        "}\n"
        "\n"
        "private enum CgsGroupFailure: Error { case child(String) }\n"
        "private enum CgsGroupLocal { @TaskLocal static var current = -1 }\n"
        "\n"
        "private actor CgsGroupGate {\n"
        "    private(set) var arrivals = 0\n"
        "    private(set) var cancelled = 0\n"
        "    private weak var observed: CgsGroupItem?\n"
        "    private var waiting: [CheckedContinuation<Void, Never>] = []\n"
        "    func observe(_ item: CgsGroupItem) { observed = item }\n"
        "    var released: Bool { observed == nil }\n"
        "    func finish() { cancelled += 1 }\n"
        "    // No child may complete until every child has started.\n"
        "    func meet(_ count: Int) async {\n"
        "        arrivals += 1\n"
        "        if arrivals == count {\n"
        "            for child in waiting { child.resume() }\n"
        "            waiting.removeAll()\n"
        "        } else {\n"
        "            await withCheckedContinuation { waiting.append($0) }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "\n"
        "private func cgsGroupSuccess(_ gate: CgsGroupGate, _ n: Int) async throws {\n"
        "    let prefix = String(repeating: \"result-\", count: 8)\n"
        "    let all = await cgsGroup(n) { i in\n"
        "        await gate.meet(n)\n"
        "        let item = CgsGroupItem(i)\n"
        "        if i == 0 { await gate.observe(item) }\n"
        "        return CgsGroupValue(item: item, name: prefix + String(i), ids: [i, i + 1])\n"
        "    }\n"
        "    precondition(all.map { $0.item.id }.sorted() == Array(0..<n))\n"
        "    for value in all {\n"
        "        let i = value.item.id\n"
        "        precondition(value.name == prefix + String(i) && value.ids == [i, i + 1])\n"
        "    }\n"
        "    let optional: [String?] = try await cgsTryGroup(n) { i in\n"
        "        try Task.checkCancellation()\n"
        "        await Task.yield()\n"
        "        return i.isMultiple(of: 2) ? nil : prefix + String(i)\n"
        "    }\n"
        "    let expected = (0..<n).filter { !$0.isMultiple(of: 2) }.map { prefix + String($0) }\n"
        "    precondition(optional.count == n && optional.compactMap { $0 }.sorted() == expected.sorted())\n"
        "}\n", swift);
    fputs(
        "\n"
        "private func cgsGroupFailure(_ n: Int) async throws {\n"
        "    let gate = CgsGroupGate()\n"
        "    let message = String(repeating: \"failed child\", count: 4)\n"
        "    do {\n"
        "        let _: [CgsGroupItem] = try await cgsTryGroup(n) { i in\n"
        "            let item = CgsGroupItem(i)\n"
        "            if i == 0 { await gate.observe(item) }\n"
        "            await gate.meet(n)\n"
        "            if i == 0 { return item }\n"
        "            if i == 1 { throw CgsGroupFailure.child(message) }\n"
        "            while !Task.isCancelled { await Task.yield() }\n"
        "            await gate.finish()\n"
        "            try Task.checkCancellation()\n"
        "            return item\n"
        "        }\n"
        "        preconditionFailure(\"missing child failure\")\n"
        "    } catch CgsGroupFailure.child(let detail) {\n"
        "        precondition(detail == message)\n"
        "    }\n"
        "    let cancelled = await gate.cancelled\n"
        "    let released = await gate.released\n"
        "    precondition(cancelled == n - 2 && released && !Task.isCancelled)\n"
        "}\n"
        "\n"
        "func testGroups() async throws {\n"
        "    let empty: [Int] = await cgsGroup(0) { _ in preconditionFailure() }\n"
        "    let none: [String] = try await cgsTryGroup(-1) { _ in preconditionFailure() }\n"
        "    precondition(empty.isEmpty && none.isEmpty)\n"
        "    for n in [1, 7, 97] {\n"
        "        let gate = CgsGroupGate()\n"
        "        try await cgsGroupSuccess(gate, n)\n"
        "        let released = await gate.released\n"
        "        precondition(released)\n"
        "    }\n"
        "    let nested = try await CgsGroupLocal.$current.withValue(37) {\n"
        "        try await cgsTryGroup(3) { i in\n"
        "            try Task.checkCancellation()\n"
        "            return await cgsGroup(5) { j in\n"
        "                precondition(CgsGroupLocal.current == 37)\n"
        "                return 5 * i + j\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    precondition(nested.flatMap { $0 }.sorted() == Array(0..<15))\n"
        "    let units: [Void] = await cgsGroup(4) { _ in }\n"
        "    precondition(units.count == 4)\n"
        "    try await cgsGroupFailure(12)\n"
        "    let gate = CgsGroupGate()\n"
        "    let parent = Task {\n"
        "        await cgsGroup(8) { i in\n"
        "            await gate.meet(8)\n"
        "            while !Task.isCancelled { await Task.yield() }\n"
        "            return i\n"
        "        }\n"
        "    }\n"
        "    while await gate.arrivals < 8 { await Task.yield() }\n"
        "    parent.cancel()\n"
        "    let joined = await parent.value\n"
        "    precondition(joined.sorted() == Array(0..<8))\n"
        "    print(\"Task groups, child failures and cancellation passed\")\n"
        "}\n", swift);
}

/* Bindings fixtures. */
/* Spell the same generic signature the compiler uses for independent
 * address-only results. High arities exercise split closure arguments. */
static void bind_declaration(CgaContext *ctx, FILE *swift, const char *name,
                             unsigned n, unsigned throwing, unsigned awaited) {
    char symbol[64];
    snprintf(symbol, sizeof(symbol), "_%s", name);
    assert(cga_emit_async_let(ctx, symbol, n, throwing, awaited));
    fprintf(swift, "@_silgen_name(\"%s\") func %s<", name, name);
    for (unsigned i = 0; i < n; ++i)
        fprintf(swift, "%s%c: Sendable", i ? ", " : "", 'A' + (int)i);
    fputs(">(", swift);
    for (unsigned i = 0; i < n; ++i)
        fprintf(swift, "%s_ f%u: @escaping @Sendable () async%s -> %c",
                i ? ", " : "", i, throwing & (1u << i) ? " throws" : "", 'A' + (int)i);
    fprintf(swift, ") async%s -> ", throwing & awaited ? " throws" : "");
    bool tuple = !awaited || (awaited & (awaited - 1));
    if (tuple) fputc('(', swift);
    bool sep = false;
    for (unsigned i = 0; i < n; ++i) {
        if (!(awaited & (1u << i))) continue;
        fprintf(swift, "%s%c", sep ? ", " : "", 'A' + (int)i);
        sep = true;
    }
    if (tuple) fputc(')', swift);
    fputc('\n', swift);
}

static void emit_bindings(CgaContext *ctx, FILE *swift) {
    assert(!cga_emit_async_let(ctx, "_bindBad", 1, 0, 1));
    assert(!cga_emit_async_let(ctx, "_bindBad", 9, 0, 0));
    assert(!cga_emit_async_let(ctx, "_bindBad", 2, 4, 1));
    assert(!cga_emit_async_let(ctx, "_bindBad", 3, 0, 8));
    for (unsigned n = 2; n <= 8; ++n) {
        char name[32];
        unsigned all = (1u << n) - 1;
        snprintf(name, sizeof(name), "bindJoin%u", n);
        bind_declaration(ctx, swift, name, n, 0, all);
        snprintf(name, sizeof(name), "bindTry%u", n);
        bind_declaration(ctx, swift, name, n, all, all);
    }
    bind_declaration(ctx, swift, "bindMixed", 3, 2, 7);
    bind_declaration(ctx, swift, "bindPartial", 3, 2, 5);
    bind_declaration(ctx, swift, "bindFirst", 2, 0, 1);
    bind_declaration(ctx, swift, "bindDiscard", 3, 7, 0);
    fputs(
        "private enum BindScope { @TaskLocal static var value = 0 }\n"
        "\n"
        "// No child may complete until all siblings have entered the gate.\n"
        "private actor BindGate {\n"
        "    let count: Int\n"
        "    var pending: [CheckedContinuation<Void, Never>] = []\n"
        "    init(_ n: Int) { count = n }\n"
        "    func arrive() async {\n"
        "        if pending.count + 1 == count {\n"
        "            let waiting = pending\n"
        "            pending.removeAll()\n"
        "            for c in waiting { c.resume() }\n"
        "        } else {\n"
        "            await withCheckedContinuation { pending.append($0) }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "\n"
        "private func bindWork(_ gate: BindGate, _ id: Int) -> @Sendable () async -> Int {\n"
        "    { await gate.arrive(); return BindScope.value + id }\n"
        "}\n"
        "\n"
        "private final class BindCounter: @unchecked Sendable {\n"
        "    private let lock = NSLock()\n"
        "    private var value = 0\n"
        "    func add(_ n: Int) { lock.lock(); value += n; lock.unlock() }\n"
        "    var total: Int { lock.lock(); defer { lock.unlock() }; return value }\n"
        "}\n"
        "\n"
        "private final class BindObject: Sendable {\n"
        "    let id: Int\n"
        "    let live: BindCounter\n"
        "    init(_ n: Int, _ tracker: BindCounter) { id = n; live = tracker; tracker.add(1) }\n"
        "    deinit { live.add(-1) }\n"
        "}\n"
        "\n"
        "private enum BindProblem: Error {\n"
        "    case failed(BindObject)\n"
        "}\n"
        "\n"
        "private struct BindPayload: Sendable {\n"
        "    let tag: BindObject\n"
        "    let text: String\n"
        "    let lanes: SIMD4<Int64>\n"
        "}\n"
        "\n"
        "private func bindResult(_ index: Int, _ fail: Int, _ capture: BindObject)\n"
        "    -> @Sendable () async throws -> BindPayload {\n"
        "    {\n"
        "        await Task.yield()\n"
        "        let marker = BindObject(index, capture.live)\n"
        "        if index == fail { throw BindProblem.failed(marker) }\n"
        "        return BindPayload(tag: marker, text: String(repeating: \"payload\", count: 41),\n"
        "                           lanes: SIMD4(Int64(capture.id), 2, 3, 4))\n"
        "    }\n"
        "}\n"
        "\n"
        "@inline(never) private func bindTracked(_ live: BindCounter, _ fail: Int) async throws {\n"
        "    let capture = BindObject(17, live)\n"
        "    do {\n"
        "        let r = try await bindTry4(bindResult(0, fail, capture), bindResult(1, fail, capture),\n"
        "                                   bindResult(2, fail, capture), bindResult(3, fail, capture))\n"
        "        precondition(fail < 0 && r.0.tag.id == 0 && r.3.tag.id == 3)\n"
        "        precondition(r.1.text.count == 287 && r.2.lanes[0] == 17)\n"
        "    } catch BindProblem.failed(let payload) {\n"
        "        precondition(payload.id == fail)\n"
        "    }\n"
        "}\n"
        "\n"
        "private func bindCancelled(_ gate: BindGate, _ tracker: BindCounter) async -> Int {\n"
        "    await gate.arrive()\n"
        "    while !Task.isCancelled { await Task.yield() }\n"
        "    tracker.add(1)\n"
        "    return 19\n"
        "}\n"
        "\n"
        "", swift);
    fputs(
        "private func bindExits() async throws {\n"
        "    let cancelled = BindCounter()\n"
        "    let a = BindGate(3)\n"
        "    let partial = await bindPartial({ await a.arrive(); return \"kept\" }, {\n"
        "        let id = await bindCancelled(a, cancelled)\n"
        "        throw BindProblem.failed(BindObject(id, BindCounter()))\n"
        "    } as @Sendable () async throws -> Int, { await a.arrive(); return 73 })\n"
        "    precondition(partial.0 == \"kept\" && partial.1 == 73 && cancelled.total == 1)\n"
        "\n"
        "    let b = BindGate(2)\n"
        "    let first = await bindFirst({ await b.arrive(); return 81 }, { await bindCancelled(b, cancelled) })\n"
        "    precondition(first == 81 && cancelled.total == 2)\n"
        "\n"
        "    let c = BindGate(3)\n"
        "    do {\n"
        "        _ = try await bindMixed({ await c.arrive(); return [1, 2, 3] }, {\n"
        "            await c.arrive()\n"
        "            throw BindProblem.failed(BindObject(57, BindCounter()))\n"
        "        } as @Sendable () async throws -> Int, { await bindCancelled(c, cancelled) })\n"
        "        preconditionFailure(\"missing child error\")\n"
        "    } catch BindProblem.failed(let payload) {\n"
        "        precondition(payload.id == 57 && cancelled.total == 3)\n"
        "    }\n"
        "\n"
        "    let d = BindGate(3)\n"
        "    let parent = Task {\n"
        "        await bindJoin2({ await bindCancelled(d, cancelled) }, { await bindCancelled(d, cancelled) })\n"
        "    }\n"
        "    await d.arrive()\n"
        "    parent.cancel()\n"
        "    let pair = await parent.value\n"
        "    precondition(pair.0 == 19 && pair.1 == 19 && cancelled.total == 5)\n"
        "    await bindDiscard({ 11 }, { \"ignored\" }, { true })\n"
        "}\n"
        "\n"
        "private func bindWide() async throws {\n"
        "    let r = await bindJoin8({ Int8(-7) }, { String(repeating: \"word\", count: 80) },\n"
        "        { Optional<Int>.none }, { [UInt64.max, 123] }, { true },\n"
        "        { SIMD4<Int64>(1, 2, 3, 4) }, { [\"key\": 9] },\n"
        "        { await bindJoin2({ false }, { \"nested\" }) })\n"
        "    precondition(r.0 == -7 && r.1.count == 320 && r.2 == nil && r.3[0] == UInt64.max)\n"
        "    precondition(r.4 && r.5[3] == 4 && r.6[\"key\"] == 9 && !r.7.0 && r.7.1 == \"nested\")\n"
        "    let gate = BindGate(2), first = BindObject(81, BindCounter())\n"
        "    let second = BindObject(82, BindCounter())\n"
        "    do {\n"
        "        _ = try await bindTry2({ () async throws -> Int in\n"
        "            await gate.arrive(); await Task.yield(); throw BindProblem.failed(first)\n"
        "        }, { () async throws -> String in\n"
        "            await gate.arrive(); throw BindProblem.failed(second)\n"
        "        })\n"
        "        preconditionFailure(\"missing simultaneous error\")\n"
        "    } catch BindProblem.failed(let e) { precondition(e === first) }\n"
        "}\n"
        "\n", swift);
    fputs(
        "func testBindings() async throws {\n"
        "    try await bindWide()\n"
        "    try await BindScope.$value.withValue(37) { try await bindMatrix() }\n"
        "    let values = try await bindMixed({ String(repeating: \"swift\", count: 100) },\n"
        "                                     { [1, 2, 3] }, { Optional<Int>.none })\n"
        "    precondition(values.0.count == 500 && values.1 == [1, 2, 3] && values.2 == nil)\n"
        "    let empty = await bindJoin2({ () }, { true })\n"
        "    precondition(empty.1)\n"
        "    let live = BindCounter()\n"
        "    for _ in 0..<16 {\n"
        "        for failure in -1..<4 {\n"
        "            try await bindTracked(live, failure)\n"
        "            precondition(live.total == 0)\n"
        "        }\n"
        "    }\n"
        "    try await bindExits()\n"
        "}\n"
        "\n"
        "", swift);
    fputs("private func bindMatrix() async throws {\n", swift);
    for (unsigned n = 2; n <= 8; ++n) {
        for (unsigned k = 0; k < 2; ++k) {
            fprintf(swift, "    do {\n        let gate = BindGate(%u)\n"
                           "        let r = %sawait bind%s%u(",
                    n, k ? "try " : "", k ? "Try" : "Join", n);
            for (unsigned i = 0; i < n; ++i)
                fprintf(swift, "%sbindWork(gate, %u)", i ? ", " : "", i);
            fputs(")\n", swift);
            for (unsigned i = 0; i < n; ++i)
                fprintf(swift, "        precondition(r.%u == %u)\n", i, 37 + i);
            fputs("    }\n", swift);
        }
    }
    fputs("}\n", swift);
}

/* Streams fixtures. */

static void emit_loop_catches(CgaContext *ctx, FILE *swift);

static void emit_streams(CgaContext *ctx, FILE *swift) {
    static const struct {
        CgaStreamOp op;
        bool throwing;
        const char *symbol, *signature;
    } cases[] = {
        {CGA_STREAM_MAKE, false, "_cgsStreamMake",
         "func cgsStreamMake<T: Sendable>(_ type: T.Type, _ policy: AsyncStream<T>.Continuation.BufferingPolicy) -> (stream: AsyncStream<T>, continuation: AsyncStream<T>.Continuation)"},
        {CGA_STREAM_SET_TERMINATION, false, "_cgsStreamSet",
         "func cgsStreamSet<T: Sendable>(_ c: AsyncStream<T>.Continuation, _ body: (@Sendable (AsyncStream<T>.Continuation.Termination) -> Void)?)"},
        {CGA_STREAM_GET_TERMINATION, false, "_cgsStreamGet",
         "func cgsStreamGet<T: Sendable>(_ c: AsyncStream<T>.Continuation) -> (@Sendable (AsyncStream<T>.Continuation.Termination) -> Void)?"},
        {CGA_STREAM_ITERATOR, false, "_cgsStreamIt",
         "func cgsStreamIt<T: Sendable>(_ stream: AsyncStream<T>) -> AsyncStream<T>.Iterator"},
        {CGA_STREAM_YIELD, false, "_cgsStreamPush",
         "func cgsStreamPush<T: Sendable>(_ c: AsyncStream<T>.Continuation, _ value: consuming T) -> AsyncStream<T>.Continuation.YieldResult"},
        {CGA_STREAM_FINISH, false, "_cgsStreamFinish",
         "func cgsStreamFinish<T: Sendable>(_ c: AsyncStream<T>.Continuation)"},
        {CGA_STREAM_NEXT, false, "_cgsStreamTake",
         "func cgsStreamTake<T: Sendable>(_ it: inout AsyncStream<T>.Iterator) async -> T?"},
        {CGA_STREAM_MAKE, true, "_cgsStreamMakeThrow",
         "func cgsStreamMakeThrow<T: Sendable>(_ type: T.Type, _ policy: AsyncThrowingStream<T, any Error>.Continuation.BufferingPolicy) -> (stream: AsyncThrowingStream<T, any Error>, continuation: AsyncThrowingStream<T, any Error>.Continuation)"},
        {CGA_STREAM_SET_TERMINATION, true, "_cgsStreamSetThrow",
         "func cgsStreamSetThrow<T: Sendable, E: Error>(_ c: AsyncThrowingStream<T, E>.Continuation, _ body: (@Sendable (AsyncThrowingStream<T, E>.Continuation.Termination) -> Void)?)"},
        {CGA_STREAM_GET_TERMINATION, true, "_cgsStreamGetThrow",
         "func cgsStreamGetThrow<T: Sendable, E: Error>(_ c: AsyncThrowingStream<T, E>.Continuation) -> (@Sendable (AsyncThrowingStream<T, E>.Continuation.Termination) -> Void)?"},
        {CGA_STREAM_ITERATOR, true, "_cgsStreamItThrow",
         "func cgsStreamItThrow<T: Sendable, E: Error>(_ stream: AsyncThrowingStream<T, E>) -> AsyncThrowingStream<T, E>.Iterator"},
        {CGA_STREAM_YIELD, true, "_cgsStreamPushThrow",
         "func cgsStreamPushThrow<T: Sendable, E: Error>(_ c: AsyncThrowingStream<T, E>.Continuation, _ value: consuming T) -> AsyncThrowingStream<T, E>.Continuation.YieldResult"},
        {CGA_STREAM_FINISH, true, "_cgsStreamFinishThrow",
         "func cgsStreamFinishThrow<T: Sendable, E: Error>(_ c: AsyncThrowingStream<T, E>.Continuation, _ failure: consuming E?)"},
        {CGA_STREAM_NEXT, true, "_cgsStreamTakeThrow",
         "func cgsStreamTakeThrow<T: Sendable, E: Error>(_ it: inout AsyncThrowingStream<T, E>.Iterator) async throws -> T?"},
    };
    assert(!cga_emit_stream(ctx, "_cgsInvalidStream", (CgaStreamOp)-1, false));
    assert(me_find_sym(&ctx->mod->me, "_cgsInvalidStream") < 0);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        assert(cga_emit_stream(ctx, cases[i].symbol, cases[i].op, cases[i].throwing));
        fprintf(swift, "@_silgen_name(\"%s\")\n%s\n", cases[i].symbol + 1, cases[i].signature);
    }
    assert(!cga_emit_stream(ctx, "_cgsStreamTake", CGA_STREAM_NEXT, false));
    fputs(
        "\n"
        "private final class CgsStreamLog: @unchecked Sendable {\n"
        "    private let lock = NSLock()\n"
        "    private var events: [Int] = []\n"
        "    func record(_ event: Int) { lock.withLock { events.append(event) } }\n"
        "    var result: [Int] { lock.withLock { events } }\n"
        "}\n"
        "\n"
        "private enum CgsStreamError: Error { case stopped(String) }\n"
        "\n"
        "private func cgsBuffered() async {\n"
        "    let (stream, sink) = cgsStreamMake(CgsStreamLog.self, .bufferingNewest(2))\n"
        "    let events = CgsStreamLog()\n"
        "    precondition(cgsStreamGet(sink) == nil)\n"
        "    weak var captured: CgsStreamLog?\n"
        "    do {\n"
        "        let marker = CgsStreamLog()\n"
        "        captured = marker\n"
        "        cgsStreamSet(sink) { _ in marker.record(9) }\n"
        "        precondition(cgsStreamGet(sink) != nil)\n"
        "    }\n"
        "    precondition(captured != nil)\n"
        "    cgsStreamSet(sink, nil)\n"
        "    precondition(captured == nil && cgsStreamGet(sink) == nil)\n"
        "    cgsStreamSet(sink) { cause in\n"
        "        guard case .finished = cause else { preconditionFailure() }\n"
        "        events.record(1)\n"
        "    }\n"
        "    let first = CgsStreamLog(), second = CgsStreamLog(), third = CgsStreamLog()\n"
        "    guard case .enqueued(1) = cgsStreamPush(sink, first),\n"
        "          case .enqueued(0) = cgsStreamPush(sink, second),\n"
        "          case .dropped(let old) = cgsStreamPush(sink, third), old === first\n"
        "    else { preconditionFailure() }\n"
        "    cgsStreamFinish(sink)\n"
        "    cgsStreamFinish(sink)\n"
        "    guard case .terminated = cgsStreamPush(sink, first) else { preconditionFailure() }\n"
        "    var reader = cgsStreamIt(stream)\n"
        "    let x = await cgsStreamTake(&reader)\n"
        "    let y = await cgsStreamTake(&reader)\n"
        "    let end = await cgsStreamTake(&reader)\n"
        "    precondition(x === second && y === third && end == nil && events.result == [1])\n"
        "}\n"
        "\n"
        "private func cgsBufferedThrowing() async throws {\n"
        "    for fail in [true, false] {\n"
        "        let (stream, sink) = cgsStreamMakeThrow(String.self, .bufferingOldest(1))\n"
        "        let events = CgsStreamLog(), text = String(repeating: \"🪁\", count: 32)\n"
        "        cgsStreamSetThrow(sink) { reason in\n"
        "            guard case .finished(let error) = reason else { preconditionFailure() }\n"
        "            if let error {\n"
        "                guard case CgsStreamError.stopped(text) = error else { preconditionFailure() }\n"
        "                events.record(2)\n"
        "            } else { events.record(1) }\n"
        "        }\n"
        "        precondition(cgsStreamGetThrow(sink) != nil)\n"
        "        guard case .enqueued(0) = cgsStreamPushThrow(sink, text),\n"
        "              case .dropped(let stop) = cgsStreamPushThrow(sink, \"extra\"), stop == \"extra\"\n"
        "        else { preconditionFailure() }\n"
        "        cgsStreamFinishThrow(sink, fail ? CgsStreamError.stopped(text) : nil)\n"
        "        cgsStreamFinishThrow(sink, nil)\n"
        "        guard case .terminated = cgsStreamPushThrow(sink, text) else { preconditionFailure() }\n"
        "        var reader = cgsStreamItThrow(stream)\n"
        "        let first = try await cgsStreamTakeThrow(&reader)\n"
        "        precondition(first == text)\n"
        "        do {\n"
        "            let end = try await cgsStreamTakeThrow(&reader)\n"
        "            precondition(end == nil && !fail)\n"
        "        } catch CgsStreamError.stopped(let data) {\n"
        "            precondition(data == text && fail)\n"
        "        }\n"
        "        let done = try await cgsStreamTakeThrow(&reader)\n"
        "        precondition(done == nil && events.result == [fail ? 2 : 1])\n"
        "    }\n"
        "}\n", swift);
    fputs(
        "\n"
        "private func cgsStreamCancellation() async throws {\n"
        "    let events = CgsStreamLog()\n"
        "    let (stream, sink) = cgsStreamMake(Int.self, .bufferingNewest(0))\n"
        "    cgsStreamSet(sink) { reason in\n"
        "        guard case .cancelled = reason else { preconditionFailure() }\n"
        "        events.record(1)\n"
        "    }\n"
        "    guard case .dropped(17) = cgsStreamPush(sink, 17) else { preconditionFailure() }\n"
        "    let consumer = Task.detached {\n"
        "        var it = cgsStreamIt(stream)\n"
        "        let received = await cgsStreamTake(&it)\n"
        "        precondition(received == 19)\n"
        "        return await cgsStreamTake(&it)\n"
        "    }\n"
        "    // A zero-capacity producer can hand off only to a waiting consumer.\n"
        "    while true {\n"
        "        let result = cgsStreamPush(sink, 19)\n"
        "        if case .enqueued = result { break }\n"
        "        guard case .dropped(19) = result else { preconditionFailure() }\n"
        "        await Task.yield()\n"
        "    }\n"
        "    consumer.cancel()\n"
        "    let value = await consumer.value\n"
        "    guard case .terminated = cgsStreamPush(sink, 23) else { preconditionFailure() }\n"
        "    cgsStreamFinish(sink)\n"
        "    precondition(value == nil && events.result == [1])\n"
        "\n"
        "    let (live, tx) = cgsStreamMakeThrow(Int.self, .unbounded)\n"
        "    cgsStreamSetThrow(tx) { reason in\n"
        "        guard case .cancelled = reason else { preconditionFailure() }\n"
        "        events.record(2)\n"
        "    }\n"
        "    let waiting = Task.detached {\n"
        "        var it = cgsStreamItThrow(live)\n"
        "        return try await cgsStreamTakeThrow(&it)\n"
        "    }\n"
        "    await Task.yield()\n"
        "    waiting.cancel()\n"
        "    let stopped = try await waiting.value\n"
        "    guard case .terminated = cgsStreamPushThrow(tx, 29) else { preconditionFailure() }\n"
        "    cgsStreamFinishThrow(tx, nil)\n"
        "    precondition(stopped == nil && events.result == [1, 2])\n"
        "}\n"
        "\n"
        "func testStreams() async throws {\n"
        "    await cgsCheckCatchLoops()\n"
        "    await cgsBuffered()\n"
        "    try await cgsBufferedThrowing()\n"
        "    try await cgsStreamCancellation()\n"
        "\n"
        "    let (feed, tx) = cgsStreamMake([Int].self, .unbounded)\n"
        "    let producer = Task.detached {\n"
        "        for i in 0..<128 {\n"
        "            await Task.yield()\n"
        "            guard case .enqueued = cgsStreamPush(tx, [i, i + 1]) else { preconditionFailure() }\n"
        "        }\n"
        "        cgsStreamFinish(tx)\n"
        "    }\n"
        "    var it = cgsStreamIt(feed)\n"
        "    for i in 0..<128 {\n"
        "        let got = await cgsStreamTake(&it)\n"
        "        precondition(got == [i, i + 1])\n"
        "    }\n"
        "    let end = await cgsStreamTake(&it)\n"
        "    precondition(end == nil)\n"
        "    await producer.value\n"
        "    print(\"Generic streams, bounded buffering and termination passed\")\n"
        "}\n", swift);
    emit_loop_catches(ctx, swift);
}

/* Nested handlers must unwind up to the target loop and keep its enclosing
 * catch alive. The same statement graph exercises both return conventions. */
static void cgs_catch_body(CgaStmt *stmt, CgaStmt *body, CgaStmt *handler) {
    stmt->kind = CGA_STMT_DO_CATCH;
    stmt->u.do_catch.body = body;
    stmt->u.do_catch.ncatches = 1;
    stmt->u.do_catch.catches[0].error_idx = -1;
    stmt->u.do_catch.catches[0].body = handler;
}

static void emit_loop_catches(CgaContext *ctx, FILE *swift) {
    enum { OUTER, INNER, NESTED, BREAK, CONTINUE, RETHROW, EACH, STEP, LEAVE, BOTH,
           LOOP, RAISE_AGAIN, REPEAT, MARK, BODY, TOP, COUNT };
    CgaStmt *s = calloc(COUNT, sizeof(*s));
    assert(s);
    CgaExpr arg[3], call[3];
    CgaExpr zero = {.kind = CGA_EXPR_INT_LIT, .type = CGA_TY_INT};
    CgaExpr yes = {.kind = CGA_EXPR_BOOL_LIT, .type = CGA_TY_BOOL, .u.bool_val = true};
    CgaExpr mark = {.kind = CGA_EXPR_CALL, .u.call = {.sym = "_cgsMarkCatch"}};
    s[BREAK].kind = CGA_STMT_BREAK;
    s[CONTINUE].kind = CGA_STMT_CONTINUE;
    s[RETHROW].kind = CGA_STMT_RETHROW;
    cgs_catch_body(&s[EACH], &s[INNER], &s[CONTINUE]);
    s[STEP].kind = CGA_STMT_FOR_RANGE;
    s[STEP].u.for_range.var_name = "i";
    s[STEP].u.for_range.start = &zero;
    s[STEP].u.for_range.end = &arg[1];
    s[STEP].u.for_range.body = &s[EACH];
    cgs_catch_body(&s[LEAVE], &s[NESTED], &s[BREAK]);
    cgs_catch_body(&s[BOTH], &s[INNER], &s[LEAVE]);
    s[LOOP].kind = CGA_STMT_WHILE;
    s[LOOP].u.while_stmt.cond = &yes;
    s[LOOP].u.while_stmt.body = &s[BOTH];
    cgs_catch_body(&s[RAISE_AGAIN], &s[RETHROW], &s[BREAK]);
    s[REPEAT] = s[LOOP];
    s[REPEAT].u.while_stmt.body = &s[RAISE_AGAIN];
    s[MARK].kind = CGA_STMT_EXPR;
    s[MARK].u.expr = &mark;
    CgaStmt *steps[] = {&s[STEP], &s[LOOP], &s[REPEAT], &s[MARK]};
    s[BODY].kind = CGA_STMT_BLOCK;
    s[BODY].u.block.stmts = steps;
    s[BODY].u.block.count = 4;
    cgs_catch_body(&s[TOP], &s[OUTER], &s[BODY]);
    for (int async = 0; async <= 1; ++async) {
        for (int i = 0; i < 3; ++i) {
            arg[i] = (CgaExpr){.kind = CGA_EXPR_INT_LIT, .type = CGA_TY_INT, .u.int_val = i + 1};
            call[i] = (CgaExpr){.kind = async ? CGA_EXPR_AWAIT : CGA_EXPR_CALL,
                .u.call = {.sym = async ? "_cgsRaiseAsync" : "_cgsRaise",
                           .tu_sym = async ? "_cgsRaiseAsyncTu" : NULL,
                           .is_async = async, .is_throwing = true, .nargs = 1,
                           .arg_tys = {CGA_TY_INT}, .args = {&arg[i]}}};
            s[i].kind = CGA_STMT_EXPR;
            s[i].u.expr = &call[i];
        }
        CgaFuncDesc fn = {.mangled_sym = async ? "_cgsAsyncCatchLoop" : "_cgsCatchLoop",
                          .is_public = true, .is_async = async, .body = &s[TOP]};
        assert(cga_emit_func(ctx, &fn));
    }
    free(s);
    fputs(
        "\n"
        "private let cgsCatchEvents = CgsStreamLog()\n"
        "private final class CgsLoopError: Error {\n"
        "    let number: Int\n"
        "    init(_ n: Int) { number = n; cgsCatchEvents.record(n) }\n"
        "    deinit { cgsCatchEvents.record(-number) }\n"
        "}\n"
        "@_silgen_name(\"cgsRaise\") public func cgsRaise(_ n: Int) throws { throw CgsLoopError(n) }\n"
        "@_silgen_name(\"cgsRaiseAsync\") public func cgsRaiseAsync(_ n: Int) async throws {\n"
        "    await Task.yield()\n"
        "    try cgsRaise(n)\n"
        "}\n"
        "@_silgen_name(\"cgsMarkCatch\") public func cgsMarkCatch() { cgsCatchEvents.record(9) }\n"
        "@_silgen_name(\"cgsCatchLoop\") func cgsCatchLoop()\n"
        "@_silgen_name(\"cgsAsyncCatchLoop\") func cgsAsyncCatchLoop() async\n"
        "\n"
        "private func cgsCheckCatchLoops() async {\n"
        "    let expected = [1, 2, -2, 2, -2, 2, 3, -3, -2, 9, -1]\n"
        "    let start = cgsCatchEvents.result.count\n"
        "    cgsCatchLoop()\n"
        "    await cgsAsyncCatchLoop()\n"
        "    precondition(Array(cgsCatchEvents.result.dropFirst(start)) == expected + expected)\n"
        "}\n", swift);
}

/* Isolation fixtures. */
/* Exercise both boundaries in generated synchronous functions.
 * The throwing wrapper's 60 calls require a 4096-byte
 * frame. The Boolean result follows 23 * 60 * 24 bytes of spill slots,
 * so its load and store both exceed the scaled 12-bit offset range. */
static void emit_sync_task_case(CgaContext *ctx, CgaFuncDesc fn, CgaExpr *call) {
    CgaStmt step = {.kind = CGA_STMT_EXPR, .u.expr = call};
    CgaStmt *steps[60];
    for (int i = 0; i < 60; ++i) steps[i] = &step;
    CgaStmt block = {.kind = CGA_STMT_BLOCK, .u.block = {steps, 60}};
    CgaStmt *blocks[24];
    for (int i = 0; i < 23; ++i) blocks[i] = &block;
    blocks[23] = fn.body;
    CgaStmt large = {.kind = CGA_STMT_BLOCK, .u.block = {blocks, 24}};
    fn.body = fn.is_throws ? &block : &large;
    fn.mangled_sym = fn.is_throws ? "_isoChecks" : "_isoQueries";
    assert(cga_emit_func(ctx, &fn));
}

static void emit_task_wrappers(CgaContext *ctx) {
    CgaExpr nanos = {.kind = CGA_EXPR_VAR, .type = CGA_TY_INT, .u.var_name = "delay"};
    CgaExpr query = {0}, call = {0};
    assert(cga_task_expr(&query, CGA_TASK_IS_CANCELLED, NULL));
    assert(!cga_task_expr(NULL, CGA_TASK_YIELD, NULL));
    assert(!cga_task_expr(&call, (CgaTaskOperation)-1, NULL));
    assert(!cga_task_expr(&call, CGA_TASK_IS_CANCELLED, &nanos));
    assert(!cga_task_expr(&call, CGA_TASK_SLEEP, NULL));
    assert(!cga_task_expr(&call, CGA_TASK_SLEEP, &query));
    assert(!cga_task_expr(&nanos, CGA_TASK_SLEEP, &nanos));
    static const struct {
        CgaTaskOperation op;
        const char *sym;
    } tasks[] = {
        {CGA_TASK_IS_CANCELLED, "_isoCancelled"}, {CGA_TASK_CHECK_CANCELLATION, "_isoCheck"},
        {CGA_TASK_SLEEP, "_isoSleep"}, {CGA_TASK_YIELD, "_isoYield"}
    };
    CgaStmt ret = {.kind = CGA_STMT_RETURN, .u.ret_expr = &call};
    for (size_t i = 0; i < sizeof(tasks) / sizeof(*tasks); ++i) {
        bool sleep = tasks[i].op == CGA_TASK_SLEEP;
        assert(cga_task_expr(&call, tasks[i].op, sleep ? &nanos : NULL));
        CgaFuncDesc fn = {
            .mangled_sym = tasks[i].sym, .is_public = true, .ret_ty = call.type,
            .nparams = sleep, .params = {{"delay", "_", CGA_TY_INT}},
            .is_async = call.u.call.is_async, .is_throws = call.u.call.is_throwing,
            .body = &ret
        };
        if (!fn.is_async) assert(!cga_emit_main_actor_func(ctx, &fn));
        if (!fn.is_async) emit_sync_task_case(ctx, fn, &call);
        assert(cga_emit_func(ctx, &fn));
    }
}

static void emit_annotated(CgaContext *ctx) {
    CgaExpr value = {.kind = CGA_EXPR_VAR, .type = CGA_TY_INT, .u.var_name = "value"};
    CgaExpr visit = {.kind = CGA_EXPR_CALL, .type = CGA_TY_INT,
        .u.call = {.sym = "_isoVisit", .ret_ty = CGA_TY_INT, .nargs = 1,
                   .args = {&value}, .arg_tys = {CGA_TY_INT}}};
    CgaExpr delay = {.kind = CGA_EXPR_INT_LIT, .type = CGA_TY_INT, .u.int_val = 10000};
    CgaExpr yielded, sleep;
    assert(cga_task_expr(&yielded, CGA_TASK_YIELD, NULL));
    assert(cga_task_expr(&sleep, CGA_TASK_SLEEP, &delay));
    CgaExpr worker = {.kind = CGA_EXPR_TASK_AWAIT, .type = CGA_TY_INT,
        .u.call = {.sym = "_isoWorker", .tu_sym = "_isoWorkerTu", .is_async = true,
                   .nargs = 1, .args = {&value}, .arg_tys = {CGA_TY_INT}, .ret_ty = CGA_TY_INT}};
    CgaStmt visit_step = {.kind = CGA_STMT_ASSIGN, .u.assign = {"value", &visit}};
    CgaStmt wait = {.kind = CGA_STMT_EXPR, .u.expr = &yielded};
    CgaStmt nap = {.kind = CGA_STMT_EXPR, .u.expr = &sleep};
    CgaStmt future = {.kind = CGA_STMT_ASSIGN, .u.assign = {"value", &worker}};
    CgaStmt done = {.kind = CGA_STMT_RETURN, .u.ret_expr = &visit};
    CgaStmt *sequence[] = {&visit_step, &wait, &visit_step, &nap, &visit_step, &future, &done};
    CgaStmt body = {.kind = CGA_STMT_BLOCK, .u.block = {sequence, 7}};
    CgaFuncDesc fn = {.mangled_sym = "_isoAnnotated", .is_public = true, .is_async = true,
        .is_throws = true, .ret_ty = CGA_TY_INT, .nparams = 1,
        .params = {{"value", "_", CGA_TY_INT}}, .body = &body};
    assert(cga_emit_main_actor_func(ctx, &fn));
    /* Check executor restoration on the exceptional resumption edge, too. */
    CgaStmt handle = {.kind = CGA_STMT_DO_CATCH, .u.do_catch = {.body = &nap, .ncatches = 1,
                       .catches = {{.error_idx = -1, .body = &done}}}};
    CgaStmt plain = {.kind = CGA_STMT_RETURN, .u.ret_expr = &value};
    CgaStmt *caught[] = {&handle, &plain};
    body.u.block.stmts = caught;
    body.u.block.count = 2;
    fn.is_throws = false;
    fn.mangled_sym = "_isoRecovery";
    assert(cga_emit_main_actor_func(ctx, &fn));
}

static void emit_isolation(CgaContext *ctx, FILE *swift) {
    emit_task_wrappers(ctx);
    emit_annotated(ctx);
    assert(cga_emit_task_sleep_for(ctx, "_isoClock"));
    assert(!cga_emit_task_sleep_for(ctx, "_isoClock"));
    const char *names[] = {"_isoSync", "_isoSyncThrow", "_isoAsync", "_isoAsyncThrow"};
    for (unsigned i = 0; i < 4; ++i) {
        assert(cga_emit_main_actor_run(ctx, names[i], (i & 2) != 0, (i & 1) != 0));
        fprintf(swift, "@_silgen_name(\"%s\") func %s<T: Sendable>(_ body: @MainActor "
                       "@Sendable ()%s%s -> T) async%s -> T\n", names[i] + 1, names[i] + 1,
                i & 2 ? " async" : "", i & 1 ? " throws" : "", i & 1 ? " throws" : "");
    }
    int entries = ctx->nentry_funclets;
    size_t size = ctx->mod->me.secs[ctx->mod->secs.text].len;
    char long_name[CG_SYM_CAP + 1];
    memset(long_name, 'x', sizeof(long_name) - 1);
    long_name[CG_SYM_CAP] = 0;
    assert(!cga_emit_main_actor_run(NULL, "_invalid", false, false));
    assert(!cga_emit_main_actor_run(ctx, NULL, false, false));
    assert(!cga_emit_main_actor_run(ctx, "", false, false));
    assert(!cga_emit_main_actor_run(ctx, long_name, false, false));
    assert(!cga_emit_main_actor_run(ctx, names[0], false, false));
    assert(ctx->nentry_funclets == entries && ctx->mod->me.secs[ctx->mod->secs.text].len == size);
    fputs(
        "@_silgen_name(\"isoChecks\") func isoChecks() throws\n"
        "@_silgen_name(\"isoQueries\") func isoQueries() -> Bool\n"
        "@_silgen_name(\"isoCancelled\") func isoCancelled() -> Bool\n"
        "@_silgen_name(\"isoCheck\") func isoCheck() throws\n"
        "@_silgen_name(\"isoSleep\") func isoSleep(_ nanos: UInt64) async throws\n"
        "@_silgen_name(\"isoYield\") func isoYield() async\n"
        "@_silgen_name(\"isoAnnotated\") func isoAnnotated(_ value: Int) async throws -> Int\n"
        "@_silgen_name(\"isoRecovery\") func isoRecovery(_ value: Int) async -> Int\n"
        "\n"
        "@MainActor @_silgen_name(\"isoVisit\") public func isoVisit(_ value: Int) -> Int {\n"
        "    MainActor.preconditionIsolated()\n"
        "    return value &+ 1\n"
        "}\n"
        "@_silgen_name(\"isoWorker\") public func isoWorker(_ value: Int) async -> Int {\n"
        "    await Task.yield()\n"
        "    return value &+ 3\n"
        "}\n"
        "private enum IsoError: Error { case failed(Int) }\n"
        "private final class IsoToken: Sendable { let id = 19 }\n"
        "\n"
        "\n", swift);
    fputs(
        "@_silgen_name(\"isoClock\") private func isoClock<C: Clock>(\n"
        "    _ delay: C.Duration, _ tolerance: C.Duration?, _ clock: C\n"
        ") async throws\n"
        "\n"
        "private struct IsoInstant: InstantProtocol {\n"
        "    let offset: Duration\n"
        "    let token: IsoToken\n"
        "    func advanced(by d: Duration) -> Self { Self(offset: offset + d, token: token) }\n"
        "    func duration(to other: Self) -> Duration { other.offset - offset }\n"
        "    static func < (x: Self, y: Self) -> Bool { x.offset < y.offset }\n"
        "    static func == (x: Self, y: Self) -> Bool { x.offset == y.offset }\n"
        "    func hash(into h: inout Hasher) { h.combine(offset) }\n"
        "}\n"
        "\n"
        "private struct IsoClock: Clock {\n"
        "    let delay: Duration\n"
        "    let tolerance: Duration?\n"
        "    let token: IsoToken\n"
        "    let fail: Bool\n"
        "    var now: IsoInstant { IsoInstant(offset: .seconds(19), token: token) }\n"
        "    var minimumResolution: Duration { .nanoseconds(1) }\n"
        "    func sleep(until deadline: IsoInstant, tolerance: Duration?) async throws {\n"
        "        precondition(deadline.token === token)\n"
        "        precondition(deadline.offset == now.offset + delay && tolerance == self.tolerance)\n"
        "        await Task.yield()\n"
        "        if fail { throw IsoError.failed(103) }\n"
        "    }\n"
        "}\n"
        "\n"
        "private func testClocks() async throws {\n"
        "    try await isoClock(.microseconds(10), nil, ContinuousClock())\n"
        "    try await isoClock(.microseconds(100), .microseconds(5), SuspendingClock())\n"
        "    for i in 0..<16 {\n"
        "        weak var observed: IsoToken?\n"
        "        do {\n"
        "            let delay = Duration.seconds(i - 7) + .nanoseconds(i)\n"
        "            let slack: Duration? = i & 1 == 0 ? nil : .milliseconds(i)\n"
        "            let token = IsoToken()\n"
        "            observed = token\n"
        "            let clock = IsoClock(delay: delay, tolerance: slack, token: token, fail: i & 2 != 0)\n"
        "            do {\n"
        "                try await isoClock(delay, slack, clock)\n"
        "                precondition(!clock.fail)\n"
        "            } catch IsoError.failed(103) { precondition(clock.fail) }\n"
        "        }\n"
        "        precondition(observed == nil)\n"
        "    }\n"
        "}\n", swift);
    fputs(
        "func testIsolation() async throws {\n"
        "    try await testClocks()\n"
        "    try isoCheck()\n"
        "    try isoChecks()\n"
        "    precondition(!isoQueries())\n"
        "    precondition(!isoCancelled())\n"
        "    try await isoSleep(0)\n"
        "    let clock = ContinuousClock()\n"
        "    let start = clock.now\n"
        "    try await isoSleep(1_000_000)\n"
        "    precondition(start.duration(to: clock.now) >= .microseconds(500))\n"
        "    await isoYield()\n"
        "\n"
        "    let token = IsoToken()\n"
        "    try await Task.detached {\n"
        "        let sample = try await isoAnnotated(35)\n"
        "        precondition(sample == 42)\n"
        "        let noError = await isoRecovery(-93)\n"
        "        precondition(noError == -93)\n"
        "        for index in 0..<32 {\n"
        "            let x = await isoSync {\n"
        "                MainActor.preconditionIsolated()\n"
        "                return (token, [index, 9, Int.min])\n"
        "            }\n"
        "            precondition(x.0 === token && x.1 == [index, 9, Int.min])\n"
        "            let y = try await isoSyncThrow {\n"
        "                MainActor.preconditionIsolated()\n"
        "                return \"sample-\" + String(index)\n"
        "            }\n"
        "            precondition(y == \"sample-\" + String(index))\n"
        "            let z = await isoAsync {\n"
        "                MainActor.preconditionIsolated()\n"
        "                await Task.yield()\n"
        "                MainActor.preconditionIsolated()\n"
        "                return [token, token]\n"
        "            }\n"
        "            precondition(z.count == 2 && z[0] === token && z[1] === token)\n"
        "            let w = try await isoAsyncThrow {\n"
        "                MainActor.preconditionIsolated()\n"
        "                try await isoSleep(10_000)\n"
        "                MainActor.preconditionIsolated()\n"
        "                return index &+ token.id\n"
        "            }\n"
        "            precondition(w == index + 19)\n"
        "        }\n"
        "        do {\n"
        "            let _: String = try await isoSyncThrow { throw IsoError.failed(101) }\n"
        "            preconditionFailure()\n"
        "        } catch IsoError.failed(101) {}\n"
        "        do {\n"
        "            let _: [IsoToken] = try await isoAsyncThrow {\n"
        "                await Task.yield()\n"
        "                throw IsoError.failed(102)\n"
        "            }\n"
        "            preconditionFailure()\n"
        "        } catch IsoError.failed(102) {}\n"
        "    }.value\n"
        "\n"
        "    let cancelled = Task.detached {\n"
        "        withUnsafeCurrentTask { $0?.cancel() }\n"
        "        precondition(isoCancelled() && Task.isCancelled)\n"
        "        precondition(isoQueries())\n"
        "        do { try isoChecks(); preconditionFailure() } catch is CancellationError {}\n"
        "        do { try isoCheck(); preconditionFailure() } catch is CancellationError {}\n", swift);
    fputs(
        "        do { try await isoSleep(1_000_000_000); preconditionFailure() } catch is CancellationError {}\n"
        "        do { _ = try await isoAnnotated(1); preconditionFailure() } catch is CancellationError {}\n"
        "        do {\n"
        "            try await isoClock(.seconds(1), nil, ContinuousClock())\n"
        "            preconditionFailure()\n"
        "        } catch is CancellationError {}\n"
        "        let recovery = await isoRecovery(11)\n"
        "        precondition(recovery == 12)\n"
        "        let observed = await isoSync { isoCancelled() }\n"
        "        precondition(observed)\n"
        "    }\n"
        "    try await cancelled.value\n"
        "    precondition(!isoCancelled())\n"
        "    print(\"Executor hops, cancellation and sleep passed\")\n"
        "}\n", swift);
}

/* Driver. */
/* Build with codegen_async.c and codegen_abi.c. Run with --emit-only
 * to write Client.swift and Structured.o into an empty directory. Link
 * the two with swiftc -swift-version 6 -parse-as-library. */
static void check_funclets(MeBuilder *m, const char *name, char *const *names, int count) {
    int base = me_find_sym(m, name);
    assert(count > 0 && base >= 0);
    assert(m->syms[base].sec_off == 0 && m->syms[base].sec_idx >= 0);
    const MeSec *s = &m->secs[m->syms[base].sec_idx];
    assert((s->flags & S_ATTR_NO_DEAD_STRIP) != 0);
    assert(s->len == (size_t)count * 4 && s->nrels == (size_t)count * 2);
    for (int i = 0; i < count; ++i) {
        uint32_t delta;
        memcpy(&delta, s->data + 4 * i, 4);
        assert(delta == 0u - 4u * (uint32_t)i);
        assert(s->rels[2 * i].r_symbolnum == (unsigned)base);
        unsigned target = s->rels[2 * i + 1].r_symbolnum;
        assert(target < m->nsyms && m->syms[target].sec_idx >= 0);
        assert(!strcmp(m->syms[target].name, names[i]));
    }
}

/* Reject a conflicting continuation before defining the public entry or
 * descriptor. A caller can then retry with another symbol in this object. */
static void check_collisions(CgaContext *ctx, CgModule *mod) {
    MeBuilder *m = &mod->me;
    const char *const taken[] = {"_busyTY0_", "_busyTQ1_", "_busyTY2_", "_busyTQ0_",
                                 "_busyTYbind3_", "l_bind__busyTu"};
    for (size_t i = 0; i < sizeof(taken) / sizeof(*taken); ++i) {
        cg_mod_init(mod, "Structured");
        cga_init(ctx, mod);
        assert(cga_emit_stream(ctx, taken[i], CGA_STREAM_FINISH, false));
        size_t syms = m->nsyms;
        size_t text = m->secs[mod->secs.text].len;
        size_t desc = m->secs[mod->secs.text_const].len;
        if (i < 2) assert(!cga_emit_main_actor_run(ctx, "_busy", true, false));
        if (i < 3) assert(!cga_emit_task_sleep_for(ctx, "_busy"));
        if (i == 3) assert(!cga_emit_stream(ctx, "_busy", CGA_STREAM_NEXT, false));
        if (i >= 4) assert(!cga_emit_async_let(ctx, "_busy", 2, 0, 3));
        assert(me_ok(m) && syms == m->nsyms && !ctx->nentry_funclets);
        assert(text == m->secs[mod->secs.text].len);
        assert(desc == m->secs[mod->secs.text_const].len);
        assert(cga_emit_task_sleep_for(ctx, "_available"));
        cga_free(ctx);
        cg_mod_free(mod);
    }
}

int main(int argc, char **argv) {
    bool emit = argc == 2 && !strcmp(argv[1], "--emit-only");
    bool mobile = argc == 2 && !strcmp(argv[1], "--cross-link");
    if (argc != 1 && !emit && !mobile) return 2;
    CgModule *mod = calloc(1, sizeof(*mod));
    CgaContext *ctx = calloc(1, sizeof(*ctx));
    assert(mod && ctx);
    check_collisions(ctx, mod);
    cg_mod_init(mod, "Structured");
    cga_init(ctx, mod);
    FILE *swift = emit || mobile ? fopen("Client.swift", "wx") : tmpfile();
    assert(swift);
    fputs("import Dispatch\nimport Foundation\nimport _Concurrency\n", swift);
    emit_isolation(ctx, swift);
    emit_groups(ctx, swift);
    assert(me_find_sym(&mod->me, "_symbolic SV") >= 0);
    emit_bindings(ctx, swift);
    emit_streams(ctx, swift);
    fputs(
        "private struct StructuredRow: Sendable, Equatable {\n"
        "    let id: Int\n"
        "    let label: String\n"
        "    let data: [Int]\n"
        "}\n"
        "\n"
        "// Two bindings run the producer and consumer concurrently. Each group\n"
        "// child retries its own value when the bounded buffer is full.\n"
        "func testPipeline() async throws {\n"
        "    let (source, sink) = cgsStreamMake(StructuredRow.self, .bufferingOldest(2))\n"
        "    let (sent, received) = try await bindTry2({\n"
        "        defer { cgsStreamFinish(sink) }\n"
        "        return try await cgsTryGroup(37) { id in\n"
        "            try isoCheck()\n"
        "            let row = try await isoAsyncThrow {\n"
        "                MainActor.preconditionIsolated()\n"
        "                try await isoSleep(1000)\n"
        "                return StructuredRow(id: id, label: String(repeating: \"row\", count: id), data: [id, id + 1])\n"
        "            }\n"
        "            while true {\n"
        "                switch cgsStreamPush(sink, row) {\n"
        "                case .enqueued: return row\n"
        "                case .dropped(let retry):\n"
        "                    precondition(retry == row)\n"
        "                    await isoYield()\n"
        "                    try isoCheck()\n"
        "                case .terminated: throw CancellationError()\n"
        "                @unknown default: preconditionFailure()\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "    }, {\n"
        "        var iterator = cgsStreamIt(source)\n"
        "        var rows = [StructuredRow]()\n"
        "        while let value = await cgsStreamTake(&iterator) {\n"
        "            rows.append(value)\n"
        "            await isoYield()\n"
        "        }\n"
        "        return rows\n"
        "    })\n"
        "    let ordered = sent.sorted { $0.id < $1.id }\n"
        "    precondition(ordered.map { $0.id } == Array(0..<37))\n"
        "    precondition(ordered == received.sorted { $0.id < $1.id })\n"
        "    guard case .terminated = cgsStreamPush(sink, ordered[0]) else { preconditionFailure() }\n"
        "    print(\"Nested group and bounded stream passed\")\n"
        "}\n", swift);
    fputs("@main struct StructuredRunner {\n"
          "    static func main() async throws {\n"
          "        try await testIsolation()\n"
          "        try await testGroups()\n"
          "        try await testBindings()\n"
          "        try await testStreams()\n"
          "        try await testPipeline()\n"
          "        print(\"Structured concurrency passed\")\n"
          "    }\n"
          "}\n", swift);
    assert(!ferror(swift) && fclose(swift) == 0);
    cga_finalize(ctx);
    assert(me_ok(&mod->me));
    check_funclets(&mod->me, "___swift_async_entry_functlets", ctx->entry_funclets, ctx->nentry_funclets);
    check_funclets(&mod->me, "___swift_async_ret_functlets", ctx->ret_funclets, ctx->nret_funclets);
    check_funclets(&mod->me, "___swift_async_cont_functlets", ctx->cont_funclets, ctx->ncont_funclets);
    if (emit) assert(cg_mod_write_obj(mod, "Structured.o", CG_PLAT_MACOS));
    if (mobile) assert(me_write_obj_plat(&mod->me, "Structured.o", PLATFORM_IOS, 0x110000, 0x1b0300));
    printf("Validated %d async entries, %d returns and %d continuations\n",
           ctx->nentry_funclets, ctx->nret_funclets, ctx->ncont_funclets);
    cga_free(ctx);
    cg_mod_free(mod);
    free(ctx);
    free(mod);
    return 0;
}
