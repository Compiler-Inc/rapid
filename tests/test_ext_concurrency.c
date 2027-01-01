#include "../compiler/concurrency_emit.h"
#include <assert.h>
#include <unistd.h>

/* Continuation tests. */
static const char continuation_tests[] =
    "@_silgen_name(\"ce_continuation_with\")\n"
    "func ceWith<T>(_ body: (CheckedContinuation<T,Never>) -> Void) async -> sending T\n"
    "@_silgen_name(\"ce_continuation_with_throwing\")\n"
    "func ceWithThrowing<T>(_ body: (CheckedContinuation<T,any Error>) -> Void) async throws -> sending T\n"
    "@_silgen_name(\"ce_continuation_resume\")\n"
    "func ceResume<T,E: Error>(_ c: CheckedContinuation<T,E>, _ value: consuming sending T)\n"
    "@_silgen_name(\"ce_continuation_throw\")\n"
    "func ceThrow<T,E: Error>(_ c: CheckedContinuation<T,E>, _ error: consuming E)\n"
    "\n"
    "private struct CFailure: Error, Equatable { let message: String }\n"
    "private final class CToken: Sendable {\n"
    "    let payload: String\n"
    "    init(_ payload: String) { self.payload = payload }\n"
    "}\n"
    "\n"
    "func testContinuation() async throws {\n"
    "    let multipleWords = String(repeating: \"ν\", count: 128)\n"
    "    let now: String = await ceWith { c in ceResume(c, multipleWords) }\n"
    "    precondition(now == multipleWords)\n"
    "    let _: Void = await ceWith { c in ceResume(c, ()) }\n"
    "    let direct: Int = await ceWith { c in c.resume(returning: -19) }\n"
    "    precondition(direct == -19)\n"
    "    let native: Int = await withCheckedContinuation { c in ceResume(c, 73) }\n"
    "    precondition(native == 73)\n"
    "    let big = [Int.min, 0, Int.max]\n"
    "    let tuple: (Int, [Int], String, Bool) = await ceWith { c in\n"
    "        ceResume(c, (4, big, multipleWords, true))\n"
    "    }\n"
    "    precondition(tuple == (4, big, multipleWords, true))\n"
    "    let later: [String] = await ceWith { c in\n"
    "        Task.detached {\n"
    "            await Task.yield()\n"
    "            ceResume(c, [multipleWords, \"ok\"])\n"
    "        }\n"
    "    }\n"
    "    precondition(later == [multipleWords, \"ok\"])\n"
    "    for i in 0..<16 {\n"
    "        let token = CToken(multipleWords)\n"
    "        let read: CToken = try await ceWithThrowing { c in ceResume(c, token) }\n"
    "        precondition(read === token)\n"
    "        let expected = CFailure(message: multipleWords + String(i))\n"
    "        do {\n"
    "            let _: [Int] = try await ceWithThrowing { c in\n"
    "                if i % 2 == 0 {\n"
    "                    ceThrow(c, expected)\n"
    "                } else {\n"
    "                    Task.detached {\n"
    "                        await Task.yield()\n"
    "                        ceThrow(c, expected)\n"
    "                    }\n"
    "                }\n"
    "            }\n"
    "            preconditionFailure(\"missing continuation error\")\n"
    "        } catch {\n"
    "            precondition(error as? CFailure == expected)\n"
    "        }\n"
    "    }\n"
    "}\n";

static const char hop_tests[] =
    "@_silgen_name(\"ce_main_hop\")\n"
    "func ceHopMain(_ body: @MainActor @Sendable () -> Void) async\n"
    "@_silgen_name(\"ce_actor_hop\")\n"
    "func ceHopActor<A: Actor>(_ actor: A, _ body: @Sendable (isolated A) -> Void) async\n"
    "\n"
    "@MainActor private final class HopLog { var value = 0 }\n"
    "private actor HopCounter {\n"
    "    var value = 0\n"
    "    func alternate(_ other: HopCounter) async {\n"
    "        self.preconditionIsolated()\n"
    "        await ceHopActor(other) { target in\n"
    "            target.preconditionIsolated()\n"
    "            target.value += 1\n"
    "        }\n"
    "        self.preconditionIsolated()\n"
    "        value += 2\n"
    "    }\n"
    "}\n"
    "\n"
    "func testHop() async throws {\n"
    "    let log = await MainActor.run { HopLog() }\n"
    "    let first = HopCounter()\n"
    "    let second = HopCounter()\n"
    "    await Task.detached {\n"
    "        for i in 1...32 {\n"
    "            await ceHopMain {\n"
    "                MainActor.preconditionIsolated()\n"
    "                log.value += i\n"
    "            }\n"
    "            await ceHopActor(first) { target in\n"
    "                target.preconditionIsolated()\n"
    "                target.value += i\n"
    "            }\n"
    "            await first.alternate(second)\n"
    "            await second.alternate(first)\n"
    "        }\n"
    "    }.value\n"
    "    let total = await MainActor.run { log.value }\n"
    "    let a = await first.value\n"
    "    let b = await second.value\n"
    "    precondition(total == 528 && a == total + 96 && b == 96)\n"
    "}\n";

/* Group tests. */
static const char group_tests[] =
    "@_silgen_name(\"ce_group_with\")\n"
    "func cgWith<T: Sendable, R>(_ t: T.Type, _ r: R.Type, _ body: (inout TaskGroup<T>) async -> R) async -> R\n"
    "@_silgen_name(\"ce_group_with_throwing\")\n"
    "func cgThrow<T: Sendable, R>(_ t: T.Type, _ r: R.Type, _ body: (inout ThrowingTaskGroup<T, any Error>) async throws -> R) async throws -> R\n"
    "@_silgen_name(\"ce_group_add\")\n"
    "func cgAdd<T: Sendable>(_ g: inout TaskGroup<T>, _ f: @escaping @Sendable () async -> T)\n"
    "@_silgen_name(\"ce_group_add_throwing\")\n"
    "func cgTryAdd<T: Sendable>(_ g: inout ThrowingTaskGroup<T, any Error>, _ f: @escaping @Sendable () async throws -> T)\n"
    "@_silgen_name(\"ce_group_next\")\n"
    "func cgNext<T: Sendable>(_ g: inout TaskGroup<T>) async -> T?\n"
    "@_silgen_name(\"ce_group_next_throwing\")\n"
    "func cgTryNext<T: Sendable, E: Error>(_ g: inout ThrowingTaskGroup<T, E>) async throws -> T?\n"
    "@_silgen_name(\"ce_group_cancel\")\n"
    "func cgCancel<T: Sendable>(_ g: inout TaskGroup<T>)\n"
    "@_silgen_name(\"ce_group_cancel_throwing\")\n"
    "func cgTryCancel<T: Sendable, E: Error>(_ g: inout ThrowingTaskGroup<T, E>)\n"
    "@_silgen_name(\"ce_group_wait\")\n"
    "func cgWait<T: Sendable>(_ g: inout TaskGroup<T>) async\n"
    "@_silgen_name(\"ce_group_wait_throwing\")\n"
    "func cgTryWait<T: Sendable, E: Error>(_ g: inout ThrowingTaskGroup<T, E>) async throws\n"
    "\n"
    "enum GroupTestError: Error { case probe }\n"
    "func testGroup() async throws {\n"
    "    let inputs = (0..<32).map { String(repeating: \"a\", count: $0 + 20) }\n"
    "    let all = await cgWith(String.self, [String].self) { g in\n"
    "        for item in inputs { cgAdd(&g) { await Task.yield(); return item } }\n"
    "        var values = [String]()\n"
    "        while let result = await cgNext(&g) { values.append(result) }\n"
    "        cgAdd(&g) { \"discard\" }\n"
    "        await cgWait(&g)\n"
    "        precondition(g.isEmpty)\n"
    "        return values.sorted()\n"
    "    }\n"
    "    precondition(all == inputs)\n"
    "    let cancelled = await cgWith(Bool.self, Bool.self) { g in\n"
    "        cgAdd(&g) { while !Task.isCancelled { await Task.yield() }; return true }\n"
    "        cgCancel(&g)\n"
    "        return await cgNext(&g) == true\n"
    "    }\n"
    "    precondition(cancelled)\n"
    "    let total = try await cgThrow(Int.self, Int.self) { g in\n"
    "        for i in 1...12 { cgTryAdd(&g) { await Task.yield(); return i } }\n"
    "        var sum = 0\n"
    "        while let n = try await cgTryNext(&g) { sum += n }\n"
    "        cgTryAdd(&g) { 9 }\n"
    "        try await cgTryWait(&g)\n"
    "        precondition(g.isEmpty)\n"
    "        cgTryCancel(&g)\n"
    "        precondition(g.isCancelled)\n"
    "        return sum\n"
    "    }\n"
    "    precondition(total == 78)\n"
    "    let drained = try await cgThrow([String].self, Bool.self) { g in\n"
    "        for i in 0..<16 {\n"
    "            cgTryAdd(&g) {\n"
    "                await Task.yield()\n"
    "                if i % 3 == 0 { throw GroupTestError.probe }\n"
    "                return inputs + [String(i)]\n"
    "            }\n"
    "        }\n"
    "        do { try await cgTryWait(&g); return false }\n"
    "        catch GroupTestError.probe { return g.isEmpty }\n"
    "    }\n"
    "    precondition(drained)\n"
    "    try await cgThrow(Void.self, Void.self) { g in\n"
    "        cgTryAdd(&g) { await Task.yield() }\n"
    "        try await cgTryWait(&g)\n"
    "        precondition(g.isEmpty)\n"
    "    }\n"
    "    for wait in [false, true] {\n"
    "        do {\n"
    "            try await cgThrow(Int.self, Void.self) { g in\n"
    "                cgTryAdd(&g) { throw GroupTestError.probe }\n"
    "                if wait { try await cgTryWait(&g) }\n"
    "                else { _ = try await cgTryNext(&g) }\n"
    "            }\n"
    "            preconditionFailure(\"lost child error\")\n"
    "        } catch GroupTestError.probe {}\n"
    "    }\n"
    "}\n";

static const char isolated_tests[] =
    "@_silgen_name(\"ce_task_isolated\")\n"
    "func iTask<T: Sendable>(_ priority: TaskPriority?, @_inheritActorContext _ body: sending @escaping @isolated(any) () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"ce_task_isolated_throwing\")\n"
    "func iThrow<T: Sendable>(_ priority: TaskPriority?, @_inheritActorContext _ body: sending @escaping @isolated(any) () async throws -> T) -> Task<T, any Error>\n"
    "@_silgen_name(\"ce_task_isolated_detached\")\n"
    "func iDetached<T: Sendable>(_ priority: TaskPriority?, _ body: sending @escaping @isolated(any) () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"ce_task_isolated_detached_throwing\")\n"
    "func iDetachThrow<T: Sendable>(_ priority: TaskPriority?, _ body: sending @escaping @isolated(any) () async throws -> T) -> Task<T, any Error>\n"
    "\n"
    "private enum IsolatedProbe: Error {\n"
    "    case failed(Int)\n"
    "    @TaskLocal static var marker = 0\n"
    "}\n"
    "\n"
    "private actor IsolatedCounter {\n"
    "    var number = 0\n"
    "    func run() async throws {\n"
    "        let first = iTask(.high) { [self] in\n"
    "            self.preconditionIsolated()\n"
    "            self.number += 1\n"
    "            await Task.yield()\n"
    "            self.preconditionIsolated()\n"
    "            precondition(Task.currentPriority >= .high)\n"
    "            return (self.number, IsolatedProbe.marker)\n"
    "        }\n"
    "        let value = await first.value\n"
    "        precondition(value == (1, 42))\n"
    "        let second: Task<Int, any Error> = iThrow(nil) { [self] in\n"
    "            self.preconditionIsolated()\n"
    "            self.number += 1\n"
    "            throw IsolatedProbe.failed(self.number + IsolatedProbe.marker)\n"
    "        }\n"
    "        do { _ = try await second.value; preconditionFailure(\"lost task failure\") }\n"
    "        catch IsolatedProbe.failed(44) {}\n"
    "        precondition(number == 2)\n"
    "    }\n"
    "}\n"
    "\n"
    "func testIsolated() async throws {\n"
    "    try await IsolatedProbe.$marker.withValue(42) {\n"
    "        try await IsolatedCounter().run()\n"
    "        let detached = iDetached(.high) { @MainActor in\n"
    "            MainActor.preconditionIsolated()\n"
    "            precondition(Task.currentPriority >= .high)\n"
    "            return IsolatedProbe.marker\n"
    "        }\n"
    "        let marker = await detached.value\n"
    "        precondition(marker == 0)\n"
    "        let failure: Task<Int, any Error> = iDetachThrow(.medium) { @MainActor in\n"
    "            MainActor.preconditionIsolated()\n"
    "            throw IsolatedProbe.failed(IsolatedProbe.marker)\n"
    "        }\n"
    "        do { _ = try await failure.value; preconditionFailure(\"lost detached failure\") }\n"
    "        catch IsolatedProbe.failed(0) {}\n"
    "        for i in 0..<24 {\n"
    "            let words = Array(repeating: \"isolated-\\(i)\", count: 60)\n"
    "            let a = iTask(nil) { await Task.yield(); return words }\n"
    "            let b = iDetached(nil) { await Task.yield(); return words }\n"
    "            let c = iThrow(.high) { words }\n"
    "            let d = iDetachThrow(nil) { words }\n"
    "            let a1 = await a.value, b1 = await b.value\n"
    "            let c1 = try await c.value, d1 = try await d.value\n"
    "            precondition(a1 == words && b1 == words && c1 == words && d1 == words)\n"
    "        }\n"
    "    }\n"
    "}\n";

/* Stream tests. */
static const char stream_tests[] =
    "@_silgen_name(\"ce_stream_make\")\n"
    "func streamMake<T: Sendable>(_ type: T.Type, _ policy: AsyncStream<T>.Continuation.BufferingPolicy) -> (stream: AsyncStream<T>, continuation: AsyncStream<T>.Continuation)\n"
    "@_silgen_name(\"ce_stream_make_throwing\")\n"
    "func streamMakeThrow<T: Sendable>(_ type: T.Type, _ policy: AsyncThrowingStream<T, any Error>.Continuation.BufferingPolicy) -> (stream: AsyncThrowingStream<T, any Error>, continuation: AsyncThrowingStream<T, any Error>.Continuation)\n"
    "@_silgen_name(\"ce_stream_yield\")\n"
    "func streamPush<T: Sendable>(_ c: AsyncStream<T>.Continuation, _ value: consuming T) -> AsyncStream<T>.Continuation.YieldResult\n"
    "@_silgen_name(\"ce_stream_yield_throwing\")\n"
    "func streamPushThrow<T: Sendable, E: Error>(_ c: AsyncThrowingStream<T, E>.Continuation, _ value: consuming T) -> AsyncThrowingStream<T, E>.Continuation.YieldResult\n"
    "@_silgen_name(\"ce_stream_finish\")\n"
    "func streamEnd<T: Sendable>(_ c: AsyncStream<T>.Continuation)\n"
    "@_silgen_name(\"ce_stream_finish_throwing\")\n"
    "func streamEndThrow<T: Sendable, E: Error>(_ c: AsyncThrowingStream<T, E>.Continuation, _ failure: consuming E?)\n"
    "@_silgen_name(\"ce_stream_next\")\n"
    "func streamTake<T: Sendable>(_ it: inout AsyncStream<T>.Iterator) async -> T?\n"
    "@_silgen_name(\"ce_stream_next_throwing\")\n"
    "func streamTakeThrow<T: Sendable, E: Error>(_ it: inout AsyncThrowingStream<T, E>.Iterator) async throws -> T?\n"
    "\n"
    "private final class StreamPayload: Sendable {\n"
    "    let index: Int\n"
    "    let text: String\n"
    "    init(_ i: Int) { index = i; text = String(repeating: \"s\", count: i + 20) }\n"
    "}\n"
    "\n"
    "private enum StreamFailure: Error { case stopped(Int) }\n"
    "\n"
    "func testStream() async throws {\n"
    "    let (stream, sink) = streamMake(StreamPayload.self, .bufferingNewest(1))\n"
    "    let first = StreamPayload(1), second = StreamPayload(2)\n"
    "    guard case .enqueued(0) = streamPush(sink, first) else { preconditionFailure() }\n"
    "    guard case .dropped(let old) = streamPush(sink, second) else { preconditionFailure() }\n"
    "    precondition(old === first)\n"
    "    streamEnd(sink)\n"
    "    streamEnd(sink)\n"
    "    guard case .terminated = streamPush(sink, first) else { preconditionFailure() }\n"
    "    var iterator = stream.makeAsyncIterator()\n"
    "    let element = await streamTake(&iterator)\n"
    "    let done = await streamTake(&iterator)\n"
    "    precondition(element === second && done == nil)\n"
    "\n"
    "    let (live, producer) = streamMake([Int].self, .unbounded)\n"
    "    let task = Task {\n"
    "        for i in 0..<128 {\n"
    "            await Task.yield()\n"
    "            _ = streamPush(producer, [i, i + 1, i + 2])\n"
    "        }\n"
    "        streamEnd(producer)\n"
    "    }\n"
    "    var consumer = live.makeAsyncIterator()\n"
    "    for i in 0..<128 {\n"
    "        let got = await streamTake(&consumer)\n"
    "        precondition(got == [i, i + 1, i + 2])\n"
    "    }\n"
    "    let final = await streamTake(&consumer)\n"
    "    precondition(final == nil)\n"
    "    await task.value\n"
    "\n"
    "    for i in 0..<16 {\n"
    "        let (feed, tx) = streamMakeThrow(String.self, .bufferingOldest(1))\n"
    "        let text = String(repeating: \"🌊\", count: 8 + i)\n"
    "        guard case .enqueued = streamPushThrow(tx, text) else { preconditionFailure() }\n"
    "        guard case .dropped(let skipped) = streamPushThrow(tx, \"skip\") else { preconditionFailure() }\n"
    "        precondition(skipped == \"skip\")\n"
    "        let problem: (any Error)? = i.isMultiple(of: 2) ? StreamFailure.stopped(i) : nil\n"
    "        streamEndThrow(tx, problem)\n"
    "        guard case .terminated = streamPushThrow(tx, text) else { preconditionFailure() }\n"
    "        var reader = feed.makeAsyncIterator()\n"
    "        let value = try await streamTakeThrow(&reader)\n"
    "        precondition(value == text)\n"
    "        do {\n"
    "            let tail = try await streamTakeThrow(&reader)\n"
    "            precondition(tail == nil && problem == nil)\n"
    "        } catch StreamFailure.stopped(let code) {\n"
    "            precondition(code == i && problem != nil)\n"
    "        }\n"
    "    }\n"
    "}\n";

static const char create_tests[] =
    "@_silgen_name(\"ce_task_create\")\n"
    "func ctCreate<T: Sendable>(_ body: @escaping @Sendable () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"ce_task_detached\")\n"
    "func ctDetached<T: Sendable>(_ body: @escaping @Sendable () async -> T) -> Task<T, Never>\n"
    "@_silgen_name(\"ce_task_create_throwing\")\n"
    "func ctCreateThrow<T: Sendable>(_ body: @escaping @Sendable () async throws -> T) -> Task<T, any Error>\n"
    "@_silgen_name(\"ce_task_detached_throwing\")\n"
    "func ctDetachedThrow<T: Sendable>(_ body: @escaping @Sendable () async throws -> T) -> Task<T, any Error>\n"
    "\n"
    "private enum CreationScope {\n"
    "    @TaskLocal static var marker: Int = 0\n"
    "}\n"
    "private enum CreationError: Error { case expected(String) }\n"
    "\n"
    "func testCreate() async throws {\n"
    "    try await CreationScope.$marker.withValue(42) {\n"
    "        let inherited = ctCreate { CreationScope.marker }\n"
    "        let detached = ctDetached { CreationScope.marker }\n"
    "        let a = await inherited.value\n"
    "        let b = await detached.value\n"
    "        precondition(a == 42 && b == 0)\n"
    "        let throwing = ctCreateThrow { CreationScope.marker }\n"
    "        let independent = ctDetachedThrow { CreationScope.marker }\n"
    "        let c = try await throwing.value\n"
    "        let d = try await independent.value\n"
    "        precondition(c == 42 && d == 0)\n"
    "    }\n"
    "\n"
    "    for i in 0..<32 {\n"
    "        let payload = Array(repeating: String(i), count: i + 1)\n"
    "        let work = ctCreate { await Task.yield(); return payload + [String(i)] }\n"
    "        let value = await work.value\n"
    "        let repeated = await work.value\n"
    "        precondition(value == payload + [String(i)] && repeated == value)\n"
    "        let token = StreamPayload(i)\n"
    "        let returned = await ctDetached { token }.value\n"
    "        precondition(returned === token)\n"
    "    }\n"
    "\n"
    "    let failing: Task<Int, any Error> = ctDetachedThrow {\n"
    "        await Task.yield()\n"
    "        throw CreationError.expected(String(repeating: \"x\", count: 64))\n"
    "    }\n"
    "    do {\n"
    "        _ = try await failing.value\n"
    "        preconditionFailure()\n"
    "    } catch CreationError.expected(let text) {\n"
    "        precondition(text.count == 64)\n"
    "    }\n"
    "\n"
    "    let cancelled = ctCreate {\n"
    "        while !Task.isCancelled { await Task.yield() }\n"
    "        return Task.isCancelled\n"
    "    }\n"
    "    cancelled.cancel()\n"
    "    let observed = await cancelled.value\n"
    "    precondition(observed)\n"
    "    let checked = ctCreateThrow {\n"
    "        while !Task.isCancelled { await Task.yield() }\n"
    "        try Task.checkCancellation()\n"
    "    }\n"
    "    checked.cancel()\n"
    "    do {\n"
    "        try await checked.value\n"
    "        preconditionFailure()\n"
    "    } catch is CancellationError {}\n"
    "}\n";

/* Task and executor tests. */
static const char task_tests[] =
    "@_silgen_name(\"ce_task_is_cancelled\") func taskCancelled() -> Bool\n"
    "@_silgen_name(\"ce_task_check_cancellation\") func checkCancellation() throws\n"
    "@_silgen_name(\"ce_task_yield\") func taskYield() async\n"
    "@_silgen_name(\"ce_main_run\") func onMain<T:Sendable>(\n"
    "    _ body: @MainActor @Sendable () throws -> T\n"
    ") async rethrows -> T\n"
    "\n"
    "enum MainFailure: Error { case number(Int) }\n"
    "\n"
    "func testTask() async throws {\n"
    "    precondition(taskCancelled() == Task.isCancelled)\n"
    "    try checkCancellation()\n"
    "    await taskYield()\n"
    "    let task = Task.detached {\n"
    "        while !taskCancelled() { await taskYield() }\n"
    "        precondition(Task.isCancelled)\n"
    "        do {\n"
    "            try checkCancellation()\n"
    "            preconditionFailure(\"cancelled task kept running\")\n"
    "        } catch is CancellationError {\n"
    "            return true\n"
    "        } catch { return false }\n"
    "    }\n"
    "    task.cancel()\n"
    "    let observed = await task.value\n"
    "    precondition(observed)\n"
    "    for i in 0..<32 {\n"
    "        let payload = [String(repeating: \"✓\", count: i + 32), String(i)]\n"
    "        let output = await onMain {\n"
    "            MainActor.preconditionIsolated()\n"
    "            return payload + [String(i &* 3)]\n"
    "        }\n"
    "        let reference = await MainActor.run { payload + [String(i &* 3)] }\n"
    "        precondition(output == reference)\n"
    "        do {\n"
    "            let _: Int = try await onMain { throw MainFailure.number(i) }\n"
    "            preconditionFailure(\"expected error\")\n"
    "        } catch MainFailure.number(let code) { precondition(code == i) }\n"
    "    }\n"
    "}\n";

/* Driver. */
static void test_preflight(void) {
    MeBuilder obj;
    me_init(&obj);
    int text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    int constants = me_sec(&obj, "__TEXT", "__const", 3, S_REGULAR);
    me_def_here(&obj, "_ce_stream_next_throwingTu", constants, true, false, false);
    assert(!ce_emit_all(&obj, text, "_ce_"));
    assert(!ce_emit(&obj, text, "_ce_stream_next_throwing", CE_STREAM_NEXT_THROWING));
    assert(!ce_emit(&obj, constants, "_other", CE_TASK_YIELD));
    assert(!obj.secs[text].len && !obj.secs[constants].len && obj.nsyms == 1);
    me_free(&obj);

    me_init(&obj);
    text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    int empty = me_sec(&obj, "__TEXT", "__const", 3, S_ZEROFILL);
    assert(!ce_emit_all(&obj, text, "_ce_"));
    assert(!ce_emit(&obj, empty, "_ce_task_create", CE_TASK_CREATE));
    assert(!obj.nsyms && !obj.secs[text].len && !obj.secs[empty].len);
    me_free(&obj);

    me_init(&obj);
    text = me_sec(&obj, "__TEXT", "__text", 2, S_REGULAR | S_ATTR_PURE_INSTRUCTIONS);
    for (int i = 1; i < ME_MAX_SECS; ++i) {
        char name[17];
        snprintf(name, sizeof(name), "__s%d", i);
        assert(me_sec(&obj, "__DATA", name, 0, S_REGULAR) == i);
    }
    assert(!ce_emit_all(&obj, text, "_ce_"));
    assert(!obj.nsyms && !obj.secs[text].len && obj.nsecs == ME_MAX_SECS);
    me_free(&obj);
}

/* Compile this file with compiler/concurrency_emit.c, then run on arm64.
 * --emit-only leaves the object and Swift client in the build directory. */
int main(int argc, char **argv) {
    test_preflight();
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "concurrency.XXXXXX";
    if (!emit_only) assert(mkdtemp(temp) && chdir(temp) == 0);
    MeBuilder obj;
    me_init(&obj);
    obj.subsections_via_symbols = true;
    int text = me_sec(&obj, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(!ce_emit(NULL, text, "_bad", CE_TASK_CREATE));
    assert(!ce_emit(&obj, -1, "_bad", CE_TASK_CREATE));
    assert(!ce_emit(&obj, text, "_bad", CE_COUNT));
    assert(!ce_emit(&obj, text, "", CE_TASK_CREATE));
    assert(!ce_name((CeOp)-1) && !ce_name(CE_COUNT));
    assert(!obj.secs[text].len && !obj.nsyms);
    assert(ce_emit_all(&obj, text, "_ce_"));
    size_t size = obj.secs[text].len;
    assert(size && !ce_emit_all(&obj, text, "_ce_"));
    assert(!ce_emit(&obj, text, "_ce_task_create", CE_TASK_CREATE));
    assert(obj.secs[text].len == size);
    for (int op = 0; op < CE_COUNT; ++op) {
        char name[128];
        int n = snprintf(name, sizeof(name), "_ce_%s", ce_name((CeOp)op));
        assert(n > 0 && (size_t)n < sizeof(name));
        int idx = me_find_sym(&obj, name);
        assert(idx >= 0 && obj.syms[idx].is_ext && obj.syms[idx].sec_idx == text);
        if (ce_is_async((CeOp)op)) {
            strcat(name, "Tu");
            int tu = me_find_sym(&obj, name);
            assert(tu >= 0 && obj.syms[tu].is_ext && obj.syms[tu].sec_idx >= 0);
            MeSym descriptor = obj.syms[tu];
            MeSec *constants = &obj.secs[descriptor.sec_idx];
            assert(descriptor.sec_off + 8 <= constants->len && !(descriptor.sec_off & 7));
            uint32_t bytes;
            memcpy(&bytes, constants->data + descriptor.sec_off + 4, 4);
            assert(bytes >= 16 && !(bytes & 7));
        }
        assert(obj.syms[idx].sec_off < size && !(obj.syms[idx].sec_off & 3));
    }
    assert(me_write_obj(&obj, "Helpers.o", 0x000e0000, 0x001b0000));
    me_free(&obj);
    FILE *f = fopen("Client.swift", "w");
    assert(f && fputs("import Foundation\n", f) >= 0);
    const char *parts[] = {
        continuation_tests, hop_tests, group_tests, isolated_tests,
        stream_tests, create_tests, task_tests
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        assert(fputs(parts[i], f) >= 0 && fputc('\n', f) != EOF);
    }
    assert(fputs("@main struct Client {\n"
                 "    static func main() async throws {\n"
                 "        try await testTask()\n"
                 "        try await testHop()\n"
                 "        try await testCreate()\n"
                 "        try await testIsolated()\n"
                 "        try await testContinuation()\n"
                 "        try await testGroup()\n"
                 "        try await testStream()\n"
                 "        print(\"concurrency differential tests passed\")\n"
                 "    }\n"
                 "}\n", f) >= 0 && fclose(f) == 0);
    printf("emitted %d native helpers (%zu bytes)\n", CE_COUNT, size);
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                  "Client.swift Helpers.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Helpers.o") && !remove("Client.swift") && !remove("client"));
    assert(!chdir("..") && !rmdir(temp));
    return 0;
}
