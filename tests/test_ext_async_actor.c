#include "../compiler/async_actor.h"
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>

/* The client, in parts of a size that every compiler accepts. */
static const char *const client[] = {
    "import Foundation\n"
    "\n"
    "@_silgen_name(\"swift_task_getCurrentExecutor\") func rawExecutor() -> (UInt, UInt)\n"
    "\n"
    "// Actors of every kind: default, with an executor of their own, generic, global.\n"
    "public actor Counter {\n"
    "    public var value = 0\n"
    "    public init() { live.add(1) }\n"
    "    deinit { live.add(-1) }\n"
    "    func add(_ n: Int) { value += n }\n"
    "}\n"
    "public final class QueueExecutor: SerialExecutor {\n"
    "    let queue = DispatchSerialQueue(label: \"client.queue\")\n"
    "    public init() { live.add(1) }\n"
    "    deinit { live.add(-1) }\n"
    "    public func enqueue(_ job: consuming ExecutorJob) {\n"
    "        let job = UnownedJob(job)\n"
    "        queue.async { job.runSynchronously(on: self.asUnownedSerialExecutor()) }\n"
    "    }\n"
    "    public func checkIsolated() { dispatchPrecondition(condition: .onQueue(queue)) }\n"
    "}\n"
    "public actor Custom {\n"
    "    let executor = QueueExecutor()\n"
    "    public nonisolated var unownedExecutor: UnownedSerialExecutor { executor.asUnownedSerialExecutor() }\n"
    "    public var value = 0\n"
    "    public init() { live.add(1) }\n"
    "    deinit { live.add(-1) }\n"
    "}\n"
    "public actor Box<T: Sendable> {\n"
    "    public var value: T\n"
    "    public init(_ value: T) { self.value = value; live.add(1) }\n"
    "    deinit { live.add(-1) }\n"
    "}\n"
    "// An actor that is an Objective-C object.\n"
    "public actor Bridged: NSObject {\n"
    "    public override init() { super.init(); live.add(1) }\n"
    "    deinit { live.add(-1) }\n"
    "}\n"
    "@globalActor public actor G { public static let shared = G() }\n"
    "\n"
    "// Results of several layouts.\n"
    "struct Big: Equatable, Sendable { var a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, name = String(repeating: \"n\", count: 40) }\n"
    "struct Failure: Error, Equatable { let text: String }\n"
    "\n"
    "final class Live: @unchecked Sendable {\n"
    "    private let lock = NSLock()\n"
    "    private var count = 0\n"
    "    func add(_ n: Int) { lock.lock(); count += n; lock.unlock() }\n"
    "    var now: Int { lock.lock(); defer { lock.unlock() }; return count }\n"
    "}\n"
    "let live = Live()\n"
    "final class Token: Sendable { init() { live.add(1) }; deinit { live.add(-1) } }\n"
    "\n"
    "// What the emitted code calls to find types and witnesses.\n"
    "@_silgen_name(\"client_counter_witness\") public func counterWitness() -> UnsafeRawPointer { witness(Counter()) }\n"
    "@_silgen_name(\"client_custom_witness\") public func customWitness() -> UnsafeRawPointer { witness(Custom()) }\n"
    "@_silgen_name(\"client_g_witness\") public func gWitness() -> UnsafeRawPointer { witness(G.shared) }\n"
    "@_silgen_name(\"client_g_shared\") public func gShared() -> G { G.shared }\n"
    "func witness(_ actor: any Actor) -> UnsafeRawPointer {\n"
    "    withUnsafeBytes(of: actor as any Actor) { $0.load(fromByteOffset: 8, as: UnsafeRawPointer.self) }\n"
    "}\n"
    "\n"
    "// Emitted functions.\n"
    "typealias Here = () -> Void\n"
    "typealias Away = @concurrent () async throws -> Void\n"
    "@_silgen_name(\"ar_visit_main\") func visitMain(_ there: @MainActor () -> Void, _ here: Here) async\n"
    "@_silgen_name(\"ar_visit_g\") func visitG(_ there: @G () -> Void, _ here: Here) async\n"
    "@_silgen_name(\"ar_visit_g_address\") func visitGAddress(_ there: @G () -> Void, _ here: Here) async\n"
    "@_silgen_name(\"ar_visit_default\") func visitDefault(_ a: Counter, _ there: (isolated Counter) -> Void, _ here: Here) async\n"
    "@_silgen_name(\"ar_visit_custom\") func visitCustom(_ a: Custom, _ there: (isolated Custom) -> Void, _ here: Here) async\n"
    "@_silgen_name(\"ar_visit_generic\") func visitGeneric<A: Actor>(_ a: A, _ there: (isolated A) -> Void, _ here: Here) async\n"
    "@_silgen_name(\"ar_visit_any\") func visitAny(_ a: any Actor, _ there: (isolated any Actor) -> Void, _ here: Here) async\n"
    "@_silgen_name(\"ar_visit_optional\") func visitOptional(_ a: (any Actor)?, _ there: (isolated (any Actor)?) -> Void, _ here: Here) async\n"
    "\n"
    "@_silgen_name(\"ar_isolated\") func isolatedParameter(_ a: isolated (any Actor)?, _ check: Here, _ away: Away) async throws -> (any Actor)?\n"
    "@_silgen_name(\"ar_isolated_counter\") func isolatedCounter(_ a: isolated Counter, _ check: Here, _ away: Away) async throws -> (any Actor)?\n"
    "@_silgen_name(\"ar_isolated_main\") @MainActor func isolatedMain(_ check: Here, _ away: Away) async throws -> (any Actor)?\n"
    "@_silgen_name(\"ar_nonsending\") nonisolated(nonsending) func nonsending(_ check: Here, _ away: Away) async throws -> (any Actor)?\n"
    "@_silgen_name(\"ar_tagged\") nonisolated(nonsending) func tagged(_ check: Here, _ away: Away) async throws -> (any Actor)?\n"
    "@_silgen_name(\"ar_chain\") nonisolated(nonsending) func chain(_ inner: nonisolated(nonsending) () async -> Int, _ check: Here) async -> Int\n"
    "@_silgen_name(\"ar_main_chain\") @MainActor func mainChain(_ check: Here) async -> Int\n"
    "\n"
    "@_silgen_name(\"ar_ping\") func ping(_ a: isolated Counter, _ b: Counter, _ rounds: Int, _ onA: Here, _ onB: Here) async -> Int\n"
    "@_silgen_name(\"ar_call_any\") func callAny(_ f: @isolated(any) () -> Int, _ here: Here) async -> Int\n"
    "@_silgen_name(\"ar_isolation_of\") func isolationOf(_ f: @isolated(any) () -> Int) -> (any Actor)?\n"
    "@_silgen_name(\"ar_value_main\") func valueMain() -> (any Actor)?\n"
    "@_silgen_name(\"ar_value_g\") func valueG() -> (any Actor)?\n"
    "@_silgen_name(\"ar_value_none\") func valueNone() -> (any Actor)?\n"
    "@_silgen_name(\"ar_value_counter\") func valueCounter(_ a: Counter) -> (any Actor)?\n"
    "\n"
    "@_silgen_name(\"ar_check_main\") func checkMain()\n"
    "@_silgen_name(\"ar_check_g\") func checkG()\n"
    "@_silgen_name(\"ar_check_default\") func checkDefault(_ a: Counter)\n"
    "@_silgen_name(\"ar_check_generic\") func checkGeneric<A: Actor>(_ a: A)\n"
    "@_silgen_name(\"ar_check_any\") func checkAny(_ a: any Actor)\n"
    "@_silgen_name(\"ar_check_optional\") func checkOptional(_ a: (any Actor)?)\n"
    "@_silgen_name(\"ar_check_function\") func checkFunction(_ f: @isolated(any) () -> Int)\n"
    "@_silgen_name(\"ar_require_main\") func requireMain()\n"
    "@_silgen_name(\"ar_require_generic\") func requireGeneric<A: Actor>(_ a: A, _ message: () -> String)\n"
    "@_silgen_name(\"ar_assert_any\") func assertAny(_ a: any Actor)\n"
    "@_silgen_name(\"ar_assume_main\") func assumeMain<T: Sendable>(_ body: @MainActor () throws -> T) throws -> T\n"
    "@_silgen_name(\"ar_assume_generic\") func assumeGeneric<A: Actor, T: Sendable>(_ a: A, _ body: (isolated A) throws -> T) throws -> T\n"
    "@_silgen_name(\"ar_assume_any\") func assumeAny<A: Actor, T: Sendable>(_ a: any Actor, _ body: (isolated A) throws -> T) throws -> T\n"
    "@_silgen_name(\"ar_assume_g\") func assumeG<T: Sendable>(_ body: (isolated G) throws -> T) throws -> T\n"
    "@_silgen_name(\"ar_main_run\") func mainRun<T: Sendable>(_ body: @MainActor @Sendable () throws -> T) async throws -> T\n"
    "@_silgen_name(\"ar_main_run_int\") func mainRunInt<T: Sendable>(_ body: @MainActor @Sendable () throws -> T) async throws -> Int\n"
    "\n"
    "// Called by emitted code.\n"
    "@_silgen_name(\"client_nonsending\") nonisolated(nonsending) public func clientNonsending() async -> Int {\n"
    "    let home = #isolation\n"
    "    await Task.yield()\n"
    "    if let home { home.preconditionIsolated() }\n"
    "    await Task { @MainActor in }.value\n"
    "    return home == nil ? 1 : 2\n"
    "}\n",

    "@_silgen_name(\"client_isolated\") public func clientIsolated(_ a: isolated (any Actor)?) async -> Int {\n"
    "    if let a { a.preconditionIsolated() }\n"
    "    await Task.yield()\n"
    "    return a == nil ? 10 : 20\n"
    "}\n"
    "\n"
    "func onGeneric() { precondition(rawExecutor() == (0, 0), \"not on the generic executor\") }\n"
    "func away() async throws {\n"
    "    await Task.yield()\n"
    "    await MainActor.run { MainActor.preconditionIsolated() }\n"
    "    await Task { @G in G.preconditionIsolated() }.value\n"
    "}\n"
    "func same(_ a: (any Actor)?, _ b: (any Actor)?) -> Bool {\n"
    "    a === b && (a == nil || witness(a!) == witness(b!))\n"
    "}\n"
    "\n"
    "// Unprotected state. Only correct isolation keeps it consistent and free of races.\n"
    "final class Plain: @unchecked Sendable { var value = 0 }\n"
    "\n"
    "func testVisits(_ rounds: Int) async {\n"
    "    let counter = Counter(), custom = Custom(), box = Box(\"generic\"), bridged = Bridged()\n"
    "    for _ in 0..<rounds {\n"
    "        var there = 0, here = 0\n"
    "        await visitMain({ MainActor.preconditionIsolated(); precondition(pthread_main_np() == 1); there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitG({ G.preconditionIsolated(); there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitGAddress({ G.preconditionIsolated(); there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitDefault(counter, { $0.preconditionIsolated(); precondition($0 === counter); $0.value += 1; there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitCustom(custom, { $0.preconditionIsolated(); $0.value += 1; there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitGeneric(box, { $0.preconditionIsolated(); $0.value += \".\"; there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitGeneric(custom, { $0.preconditionIsolated(); $0.value += 1; there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitGeneric(bridged, { $0.preconditionIsolated(); there += 1 }, { onGeneric(); here += 1 })\n"
    "        await visitGeneric(MainActor.shared, { $0.preconditionIsolated(); there += 1 }, { onGeneric(); here += 1 })\n"
    "        for a in [counter, custom, box, bridged, G.shared, MainActor.shared] as [any Actor] {\n"
    "            await visitAny(a, { $0.preconditionIsolated(); precondition(same($0, a)); there += 1 }, { onGeneric(); here += 1 })\n"
    "            await visitOptional(a, { $0!.preconditionIsolated(); precondition(same($0, a)); there += 1 }, { onGeneric(); here += 1 })\n"
    "        }\n"
    "        await visitOptional(nil, { precondition($0 == nil); onGeneric(); there += 1 }, { onGeneric(); here += 1 })\n"
    "        precondition(there == 44 && here == 44, \"\\(there) \\(here)\")\n"
    "    }\n"
    "    let a = await counter.value, b = await custom.value, c = await box.value\n"
    "    precondition(a == 2 * rounds && b == 4 * rounds && c.count == 7 + 2 * rounds)\n"
    "    // As a function value, through a thunk that swiftc makes.\n"
    "    let visit: (Counter, (isolated Counter) -> Void, Here) async -> Void = visitDefault\n"
    "    var n = 0\n"
    "    await visit(counter, { $0.preconditionIsolated(); n += 1 }, { n += 1 })\n"
    "    precondition(n == 4)\n"
    "}\n"
    "\n"
    "// Hands its own isolation on, exactly as it came.\n"
    "nonisolated(nonsending) func relay() async -> Int {\n"
    "    let seen = try? await nonsending({}, away)\n"
    "    let home = #isolation               // an autoclosure would not have it\n"
    "    guard let seen, let home else { return 6 }\n"
    "    return same(seen, home) ? 5 : 7\n"
    "}\n",

    "extension Counter {\n"
    "    func callsOut(_ expect: (any Actor)?) async throws {\n"
    "        let check = { self.preconditionIsolated() }\n"
    "        let seen = try await nonsending(check, away)\n"
    "        preconditionIsolated()\n"
    "        precondition(same(seen, self))\n"
    "        let other = try await isolatedParameter(self, check, away)\n"
    "        preconditionIsolated()\n"
    "        precondition(same(other, self))\n"
    "        let mine = try await isolatedCounter(self, check, away)\n"
    "        precondition(same(mine, self))\n"
    "        let sum = await chain({ await clientNonsending() }, check)\n"
    "        preconditionIsolated()\n"
    "        precondition(sum == 22)\n"
    "        let flagged = try await tagged(check, away)\n"
    "        preconditionIsolated()\n"
    "        precondition(same(flagged, self))\n"
    "        let deep = await chain(relay, check)\n"
    "        precondition(deep == 25, \"\\(deep)\")\n"
    "        do {\n"
    "            _ = try await nonsending(check) { await Task.yield(); throw Failure(text: \"ns\") }\n"
    "            preconditionFailure()\n"
    "        } catch { preconditionIsolated(); precondition(error as? Failure == Failure(text: \"ns\")) }\n"
    "        do {\n"
    "            _ = try await isolatedParameter(self, check) { await Task.yield(); throw Failure(text: \"iso\") }\n"
    "            preconditionFailure()\n"
    "        } catch { preconditionIsolated(); precondition(error as? Failure == Failure(text: \"iso\")) }\n"
    "    }\n"
    "}\n"
    "extension Custom {\n"
    "    func callsOut() async throws {\n"
    "        let seen = try await nonsending({ self.preconditionIsolated() }, away)\n"
    "        preconditionIsolated()\n"
    "        precondition(same(seen, self))\n"
    "        let sum = await chain({ await clientNonsending() }, { self.preconditionIsolated() })\n"
    "        preconditionIsolated()\n"
    "        precondition(sum == 22)\n"
    "    }\n"
    "}\n"
    "@MainActor func mainCallsOut() async throws {\n"
    "    let seen = try await nonsending({ MainActor.preconditionIsolated() }, away)\n"
    "    precondition(pthread_main_np() == 1 && same(seen, MainActor.shared))\n"
    "    let other = try await isolatedMain({ MainActor.preconditionIsolated() }, away)\n"
    "    precondition(pthread_main_np() == 1 && same(other, MainActor.shared))\n"
    "    let sum = await chain({ await clientNonsending() }, { MainActor.preconditionIsolated() })\n"
    "    precondition(pthread_main_np() == 1 && sum == 22)\n"
    "    let main = await mainChain { MainActor.preconditionIsolated() }\n"
    "    precondition(main == 22)\n"
    "}\n"
    "@concurrent func genericCallsOut() async throws {\n"
    "    let seen = try await nonsending(onGeneric, away)\n"
    "    onGeneric()\n"
    "    precondition(seen == nil)\n"
    "    let other = try await isolatedParameter(nil, onGeneric, away)\n"
    "    precondition(other == nil)\n"
    "    let sum = await chain({ await clientNonsending() }, onGeneric)\n"
    "    precondition(sum == 11)\n"
    "    let main = try await isolatedMain({ MainActor.preconditionIsolated() }, away)\n"
    "    precondition(same(main, MainActor.shared))\n"
    "    onGeneric()\n"
    "}\n"
    "func testIsolated(_ rounds: Int) async throws {\n"
    "    for _ in 0..<rounds {\n"
    "        try await Counter().callsOut(nil)\n"
    "        try await Custom().callsOut()\n"
    "        try await mainCallsOut()\n"
    "        try await genericCallsOut()\n"
    "    }\n"
    "}\n",

    "\n"
    "func testFunctions(_ rounds: Int) async {\n"
    "    for _ in 0..<rounds {\n"
    "        let token = Token()\n"
    "        let onMain: @isolated(any) () -> Int = { @MainActor in _ = token; MainActor.preconditionIsolated(); return 1 }\n"
    "        let onG: @isolated(any) () -> Int = { @G in _ = token; G.preconditionIsolated(); return 2 }\n"
    "        let free: @isolated(any) () -> Int = { _ = token; onGeneric(); return 3 }\n"
    "        let a = await callAny(onMain, onGeneric), b = await callAny(onG, onGeneric), c = await callAny(free, onGeneric)\n"
    "        precondition(a == 1 && b == 2 && c == 3)\n"
    "        precondition(same(isolationOf(onMain), MainActor.shared) && same(isolationOf(onG), G.shared) && isolationOf(free) == nil)\n"
    "        let counter = Counter()\n"
    "        precondition(same(valueMain(), MainActor.shared) && same(valueG(), G.shared) && valueNone() == nil)\n"
    "        precondition(same(valueCounter(counter), counter))\n"
    "    }\n"
    "}\n"
    "\n"
    "extension Counter {\n"
    "    func checks() throws {\n"
    "        checkDefault(self); checkGeneric(self); checkAny(self); checkOptional(self); assertAny(self)\n"
    "        requireGeneric(self) { preconditionFailure(\"message evaluated\") }\n"
    "        value = 5\n"
    "        let n = try assumeGeneric(self) { $0.value += 1; return $0.value }\n"
    "        let s = try assumeGeneric(self) { _ in String(repeating: \"s\", count: 50) }\n"
    "        let big = try assumeAny(self) { (a: isolated Counter) in a.preconditionIsolated(); return Big() }\n"
    "        try assumeGeneric(self) { $0.value += 1 }\n"
    "        precondition(n == 6 && s.count == 50 && big == Big() && value == 7)\n"
    "        do { _ = try assumeAny(self) { (_: isolated Counter) -> Token in throw Failure(text: \"any\") }; preconditionFailure() }\n"
    "        catch { precondition(error as? Failure == Failure(text: \"any\")) }\n"
    "    }\n"
    "}\n"
    "extension Custom {\n"
    "    func checks() throws {\n"
    "        checkGeneric(self); checkAny(self); requireGeneric(self) { \"\" }\n"
    "        let token = try assumeGeneric(self) { $0.value += 1; return Token() }\n"
    "        _ = token\n"
    "        precondition(value == 1)\n"
    "    }\n"
    "}\n"
    "@G func gChecks() throws {\n"
    "    checkG()\n"
    "    let t = try assumeG { g in g.preconditionIsolated(); return Token() }\n"
    "    _ = t\n"
    "    do { try assumeG { _ in throw Failure(text: \"g\") }; preconditionFailure() }\n"
    "    catch { precondition(error as? Failure == Failure(text: \"g\")) }\n"
    "}\n"
    "@MainActor func mainChecks() throws {\n"
    "    checkMain(); requireMain(); checkFunction({ @MainActor in 1 }); checkOptional(MainActor.shared); checkOptional(nil); checkGeneric(MainActor.shared); checkAny(MainActor.shared)\n"
    "    let n = try assumeMain { 41 }\n"
    "    let big = try assumeMain { Big() }\n"
    "    let token = try assumeMain { Token() }\n"
    "    _ = token\n"
    "    try assumeMain { }\n"
    "    precondition(n == 41 && big == Big())\n"
    "    do { _ = try assumeMain { () throws -> String in throw Failure(text: \"main\") }; preconditionFailure() }\n"
    "    catch { precondition(error as? Failure == Failure(text: \"main\")) }\n"
    "}\n"
    "func testChecks(_ rounds: Int) async throws {\n"
    "    for _ in 0..<rounds {\n"
    "        checkOptional(nil); checkFunction({ 1 })    // no isolation, nothing to check\n"
    "        try await Counter().checks()\n"
    "        try await Custom().checks()\n"
    "        try await gChecks()\n"
    "        try await mainChecks()\n"
    "    }\n"
    "}\n",

    "\n"
    "func testRun(_ rounds: Int) async throws {\n"
    "    for i in 0..<rounds {\n"
    "        let n = try await mainRun { MainActor.preconditionIsolated(); return i }\n"
    "        let m = try await mainRunInt { MainActor.preconditionIsolated(); return i + 1 }\n"
    "        let big = try await mainRun { Big() }\n"
    "        let token = try await mainRun { Token() }\n"
    "        _ = token\n"
    "        try await mainRun { }\n"
    "        precondition(n == i && m == i + 1 && big == Big(), \"\\(n) \\(m) \\(i) \\(big)\")\n"
    "        do { _ = try await mainRun { () throws -> Token in throw Failure(text: \"run\") }; preconditionFailure() }\n"
    "        catch { precondition(error as? Failure == Failure(text: \"run\")) }\n"
    "        do { _ = try await mainRunInt { () throws -> Int in throw Failure(text: \"int\") }; preconditionFailure() }\n"
    "        catch { precondition(error as? Failure == Failure(text: \"int\")) }\n"
    "    }\n"
    "}\n"
    "\n"
    "// Many tasks change plain memory, protected by nothing but the emitted hops.\n"
    "func testRaces(_ width: Int, _ rounds: Int) async throws {\n"
    "    let counter = Counter(), custom = Custom()\n"
    "    let onMain = Plain(), onG = Plain(), onCounter = Plain(), onCustom = Plain(), mixed = Plain()\n"
    "    try await withThrowingTaskGroup(of: Void.self) { group in\n"
    "        for task in 0..<width {\n"
    "            group.addTask {\n"
    "                for _ in 0..<rounds {\n"
    "                    await visitMain({ onMain.value += 1 }, {})\n"
    "                    await visitG({ onG.value += 1 }, {})\n"
    "                    await visitDefault(counter, { _ in onCounter.value += 1 }, {})\n"
    "                    await visitCustom(custom, { _ in onCustom.value += 1 }, {})\n"
    "                    await visitAny(counter, { _ in onCounter.value += 1 }, {})\n"
    "                    // The check runs before and after a real suspension.\n"
    "                    _ = try await isolatedParameter(counter, { onCounter.value += 1 }, { await Task.yield() })\n"
    "                    _ = try await mainRun { onMain.value += 1 }\n"
    "                    _ = await callAny({ @MainActor in onMain.value += 1; return 0 }, {})\n"
    "                    let a: any Actor = task % 2 == 0 ? counter : custom\n"
    "                    _ = try await isolatedParameter(a, { (task % 2 == 0 ? onCounter : onCustom).value += 1 }, away)\n"
    "                    _ = mixed\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "        // Cancelled tasks still have to hop.\n"
    "        group.addTask {\n"
    "            withUnsafeCurrentTask { $0!.cancel() }\n"
    "            await visitMain({ MainActor.preconditionIsolated(); onMain.value += 1 }, onGeneric)\n"
    "            await visitDefault(counter, { $0.preconditionIsolated(); onCounter.value += 1 }, onGeneric)\n"
    "        }\n"
    "        try await group.waitForAll()\n"
    "    }\n"
    "    let total = width * rounds\n"
    "    await MainActor.run { precondition(onMain.value == 4 * total + 2, \"\\(onMain.value)\") }\n"
    "    await visitG({ precondition(onG.value == 2 * total) }, {})\n"
    "    await visitDefault(counter, { _ in precondition(onCounter.value == 7 * total + 2, \"\\(onCounter.value)\") }, {})\n"
    "    await visitCustom(custom, { _ in precondition(onCustom.value == 3 * total, \"\\(onCustom.value)\") }, {})\n"
    "}\n",

    "\n"
    "// An actor stays usable while one of its methods is suspended.\n"
    "func testReentrancy(_ rounds: Int) async throws {\n"
    "    let counter = Counter()\n"
    "    for i in 0..<rounds {\n"
    "        let order = Plain()\n"
    "        _ = try await isolatedCounter(counter, { order.value = order.value * 10 + 1 }) {\n"
    "            await counter.add(1)            // runs while the caller is suspended\n"
    "            await visitDefault(counter, { _ in order.value = order.value * 10 + 2 }, {})\n"
    "        }\n"
    "        let n = await counter.value\n"
    "        precondition(n == i + 1 && order.value == 1221, \"\\(order.value)\")\n"
    "    }\n"
    "}\n"
    "\n"
    "// Many hops in one loop must not use up the stack, nor lose their order.\n"
    "func testPing(_ rounds: Int) async {\n"
    "    let a = Counter(), b = Counter(), state = Plain()\n"
    "    let n = await ping(a, b, rounds, { a.preconditionIsolated(); state.value += 1 }, { b.preconditionIsolated(); state.value -= 1 })\n"
    "    precondition(n == rounds && state.value == 1, \"\\(n) \\(state.value)\")\n"
    "}\n"
    "\n"
    "// Classes whose deallocating deinit is replaced by an emitted isolated one.\n"
    "public final class MainDeinit { let token = Token(); deinit { MainActor.preconditionIsolated(); finished.signal() } }\n"
    "public actor CustomDeinit {\n"
    "    static let executor = QueueExecutor()\n"
    "    let token = Token()\n"
    "    public nonisolated var unownedExecutor: UnownedSerialExecutor { Self.executor.asUnownedSerialExecutor() }\n"
    "    public init() {}\n"
    "    deinit { if exchanged { Self.executor.checkIsolated() }; finished.signal() }\n"
    "}\n"
    "public final class GDeinit { let token = Token(); deinit { G.preconditionIsolated(); finished.signal() } }\n"
    "public actor ActorDeinit {\n"
    "    let token = Token()\n"
    "    var value = 0\n"
    "    public init() {}\n"
    "    func touch() { value += 1 }\n"
    "    deinit {\n"
    "        let touched = value\n"
    "        let me = UInt(bitPattern: Unmanaged.passUnretained(self).toOpaque())\n"
    "        precondition(rawExecutor() == (me, 0) && touched == 1)\n"
    "        finished.signal()\n"
    "    }\n"
    "}\n"
    "let finished = DispatchSemaphore(value: 0)\n"
    "// Out of the optimizer's sight, so that a release goes through the metadata.\n"
    "@inline(never) func newMainDeinit() -> AnyObject { MainDeinit() }\n"
    "@inline(never) func newGDeinit() -> AnyObject { GDeinit() }\n"
    "@inline(never) func newCustomDeinit() -> AnyObject { CustomDeinit() }\n"
    "@_silgen_name(\"client_custom_deinit_witness\") public func customDeinitWitness() -> UnsafeRawPointer { deinitWitness }\n"
    "nonisolated(unsafe) var exchanged = false\n"
    "nonisolated(unsafe) let deinitWitness = witness(CustomDeinit())\n"
    "@inline(never) func newActorDeinit() -> ActorDeinit { ActorDeinit() }\n"
    "@_silgen_name(\"ar_deinit_main\") func deinitMain()\n"
    "@_silgen_name(\"ar_deinit_g\") func deinitG()\n"
    "@_silgen_name(\"ar_deinit_actor\") func deinitActor()\n"
    "@_silgen_name(\"ar_symbol\") func emitted(_ index: Int) -> UInt\n"
    "func replaceDeinit(_ type: AnyClass, _ index: Int) {\n"
    "    let metadata = unsafeBitCast(type, to: UnsafeMutableRawPointer.self)\n"
    "    metadata.storeBytes(of: emitted(index), toByteOffset: -16, as: UInt.self)\n"
    "}\n"
    "func waitFinished() { precondition(finished.wait(timeout: .now() + 10) == .success) }\n"
    "func testDeinit(_ rounds: Int) async {\n"
    "    replaceDeinit(MainDeinit.self, 0)\n"
    "    replaceDeinit(GDeinit.self, 1)\n"
    "    replaceDeinit(ActorDeinit.self, 2)\n"
    "    _ = deinitWitness                   // made and freed before the exchange\n"
    "    precondition(finished.wait(timeout: .now()) == .success)\n"
    "    exchanged = true\n"
    "    replaceDeinit(CustomDeinit.self, 3)\n"
    "    for _ in 0..<rounds {\n"
    "        await Task.detached { _ = newMainDeinit() }.value       // from another executor\n"
    "        await withCheckedContinuation { c in DispatchQueue.global().async { waitFinished(); c.resume() } }\n"
    "        await MainActor.run { _ = newMainDeinit(); waitFinished() }    // at once\n"
    "        _ = newGDeinit()\n"
    "        await withCheckedContinuation { c in DispatchQueue.global().async { waitFinished(); c.resume() } }\n"
    "        await Task { @G in _ = newGDeinit(); precondition(finished.wait(timeout: .now()) == .success) }.value\n"
    "        _ = newCustomDeinit()\n"
    "        await withCheckedContinuation { c in DispatchQueue.global().async { waitFinished(); c.resume() } }\n"
    "        do { let a = newActorDeinit(); await a.touch() }\n"
    "        await withCheckedContinuation { c in DispatchQueue.global().async { waitFinished(); c.resume() } }\n"
    "    }\n"
    "}\n",

    "\n"
    "func assumeMainSwift(_ file: StaticString) { _ = MainActor.assumeIsolated({ 1 }, file: file, line: 77) }\n"
    "func assumeGSwift(_ file: StaticString) { _ = G.shared.assumeIsolated({ _ in 1 }, file: file, line: 77) }\n"
    "// Each failure stops the program. The harness compares ours with the library's own.\n"
    "func fail(_ name: String) async throws {\n"
    "    let counter = Counter(), custom = Custom()\n"
    "    let file: StaticString = \"Client/Client.swift\"\n"
    "    switch name {\n"
    "    case \"check_main\": checkMain()\n"
    "    case \"check_g\": checkG()\n"
    "    case \"check_default\": checkDefault(counter)\n"
    "    case \"check_generic\": checkGeneric(counter)\n"
    "    case \"check_custom\": checkGeneric(custom)\n"
    "    case \"check_any\": checkAny(MainActor.shared)\n"
    "    case \"check_optional\": checkOptional(counter)\n"
    "    case \"check_function\": checkFunction({ @MainActor in 1 })\n"
    "    case \"require_main\": requireMain()\n"
    "    case \"require_main_swift\": MainActor.shared.preconditionIsolated(file: file, line: 77)\n"
    "    case \"require_generic\": requireGeneric(G.shared) { \"the message\" }\n"
    "    case \"require_generic_swift\": G.shared.preconditionIsolated(\"the message\", file: file, line: 77)\n"
    "    case \"assume_main\": _ = try assumeMain { 1 }\n"
    "    case \"assume_main_swift\": assumeMainSwift(file)\n"
    "    case \"assume_generic\": _ = try assumeGeneric(G.shared) { _ in 1 }\n"
    "    case \"assume_generic_swift\": assumeGSwift(file)\n"
    "    case \"assert_any\": assertAny(G.shared)\n"
    "    case \"assert_any_swift\": (G.shared as any Actor).assertIsolated(file: file, line: 77)\n"
    "    default: preconditionFailure(\"unknown case\")\n"
    "    }\n"
    "    print(\"passed\")\n"
    "}\n"
    "\n"
    "@main struct Client {\n"
    "    static func main() async throws { try await work() }\n"
    "    @concurrent static func work() async throws {\n"
    "        let arguments = CommandLine.arguments\n"
    "        setvbuf(stdout, nil, _IOLBF, 0)\n"
    "        if arguments.count > 2 { try await fail(arguments[2]); return }\n"
    "        let part = arguments.count > 1 ? arguments[1] : \"all\"\n"
    "        let some = ProcessInfo.processInfo.environment[\"ROUNDS\"].flatMap { Int($0) } ?? 50\n"
    "        let all = part == \"all\", owned = CFGetRetainCount(G.shared)\n"
    "        if all || part == \"visits\" { await testVisits(some) }\n"
    "        if all || part == \"isolated\" { try await testIsolated(some) }\n"
    "        if all || part == \"functions\" { await testFunctions(some) }\n"
    "        if all || part == \"checks\" { try await testChecks(some) }\n"
    "        if all || part == \"run\" { try await testRun(some) }\n"
    "        if all || part == \"races\" { try await testRaces(12, some) }\n"
    "        if all || part == \"reentrancy\" { try await testReentrancy(some) }\n"
    "        if part == \"racy\" {             // the control for the race detector\n"
    "            let shared = Plain()\n"
    "            await withTaskGroup(of: Void.self) { group in\n"
    "                for _ in 0..<8 { group.addTask { for _ in 0..<20_000 { shared.value += 1 } } }\n"
    "            }\n"
    "        }\n"
    "        if all || part == \"ping\" { await testPing(some * 1000) }\n"
    "        if all || part == \"deinit\" { await testDeinit(some) }\n"
    "        // The scopes gave back every reference to a shared instance.\n"
    "        let extra = part == \"deinit\" || all ? 1 : 0     // the static executor stays\n"
    "        for _ in 0..<500 where live.now != extra || CFGetRetainCount(G.shared) != owned { try await Task.sleep(nanoseconds: 2_000_000) }\n"
    "        precondition(live.now == extra, \"leaked \\(live.now)\")\n"
    "        precondition(CFGetRetainCount(G.shared) == owned, \"\\(CFGetRetainCount(G.shared)) \\(owned)\")\n"
    "        print(\"ok \\(part)\")\n"
    "    }\n"
    "}\n"
};

/* ---- Emission helpers ---- */

typedef struct {
    AfModule a;
    CgModule mod;
    MeBuilder *m;
    int t;
} Out;

static void word(Out *o, uint32_t w) { me_emit_u32(o->m, o->t, w); }
static size_t here(Out *o) { return o->m->secs[o->t].len; }

static AfFunc *start(Out *o, const char *symbol, bool throws) {
    AfFunc *f = af_begin(&o->a, &(AfOptions){ .symbol = symbol, .linkage = AF_PUBLIC, .throws = throws });
    assert(f);
    return f;
}

/* Keep count argument registers from first in consecutive context slots. */
static AfMem keep(AfFunc *f, int first, int count) {
    AfMem slot = af_slot(f, (uint32_t)count * 8, 8);
    for (int i = 0; i < count; ++i)
        af_store(af_builder(f), af_text(f), first + i, af_at(slot, (uint32_t)i * 8), 8);
    return slot;
}

/* Call a borrowed synchronous thick function whose arguments are loaded. */
static void call_sync(Out *o, AfMem closure) {
    af_load(o->m, o->t, 16, closure, 8);
    af_load(o->m, o->t, 20, af_at(closure, 8), 8);
    word(o, 0xD63F0200u);               /* blr x16 */
}

static void await_closure(AfFunc *f, AfMem closure, bool throws) {
    AfCall call;
    af_call_begin(f, &call, (AfCallee){ .kind = AF_CALLEE_CLOSURE, .mem = closure, .throws = throws });
    af_call_end(f, &call);
}

static AfMeta accessor(const char *symbol) { return (AfMeta){ .kind = AF_META_ACCESSOR, .symbol = symbol }; }
static AfMeta stored(AfMem mem) { return (AfMeta){ .kind = AF_META_MEM, .mem = mem }; }

static AfIso counter(AfMem value) {
    return (AfIso){ .kind = AF_ISO_ACTOR, .value = value, .default_actor = true,
                    .type = accessor("_$s6Client7CounterCMa"), .witness = accessor("_client_counter_witness") };
}
static AfIso custom(AfMem value) {
    return (AfIso){ .kind = AF_ISO_ACTOR, .value = value,
                    .type = accessor("_$s6Client6CustomCMa"), .witness = accessor("_client_custom_witness") };
}
static AfIso global(bool address) {
    AfIso iso = { .kind = AF_ISO_GLOBAL, .default_actor = !address,
                  .type = accessor("_$s6Client1GCMa"), .witness = accessor("_client_g_witness") };
    if (address) iso.shared_address = "_$s6Client1GC6sharedACvau";
    else iso.shared = "_client_g_shared";
    return iso;
}

/* ---- Async functions ---- */

/* func(actor?, there, here): here on the generic executor, there on the actor, twice.
 * The second hop to the same place must not cost anything. */
static void visit(Out *o, const char *symbol, AfIso iso, int words, bool generic) {
    AfFunc *f = start(o, symbol, false);
    AfMem value = keep(f, 0, words), there = keep(f, words, 2), back = keep(f, words + 2, 2);
    if (words) iso.value = value;
    if (generic) {
        AfMem types = keep(f, words + 4, 2);
        iso.type = stored(types);
        iso.witness = stored(af_at(types, 8));
    }
    AfIsoWhere where = {0};
    AfIsoScope home, target;
    af_iso_open(f, &where, &home, (AfIso){ .kind = AF_ISO_NONE }, false);
    af_iso_open(f, &where, &target, iso, true);
    af_iso_hop(f, &where, &home);
    call_sync(o, back);
    af_iso_hop(f, &where, &target);
    for (int i = 0; i < 2; ++i) {
        size_t before = here(o);
        af_iso_hop(f, &where, &target);
        assert(here(o) == before);
        af_iso_pass(f, &target, 0, false);
        call_sync(o, there);
    }
    af_iso_hop(f, &where, &home);
    af_iso_close(f, &target);
    call_sync(o, back);
    af_iso_close(f, &home);
    af_return(f);
    assert(af_end(f));
}

/* func(isolation, check, away) async throws -> (any Actor)?, isolated in any way: check,
 * await away, which leaves the executor, then check again on both ways out. */
static void isolated(Out *o, const char *symbol, AfIso iso, int words) {
    AfFunc *f = start(o, symbol, true);
    AfMem value = keep(f, 0, words), check = keep(f, words, 2), away = keep(f, words + 2, 2);
    AfMem result = af_slot(f, 16, 8), error = af_slot(f, 8, 8);
    if (words) iso.value = value;
    AfIsoWhere where = {0};
    AfIsoScope self;
    AfBlock failed = af_block(f);
    af_iso_open(f, &where, &self, iso, true);
    size_t before = here(o);
    af_iso_hop(f, &where, &self);
    assert((here(o) == before) == (iso.kind == AF_ISO_CALLER));
    call_sync(o, check);
    await_closure(f, away, true);
    af_iso_left(&where);
    af_store(o->m, o->t, 20, error, 8);     /* blocks keep no registers */
    af_branch_zero(f, 20, true, false, failed);
    af_iso_hop(f, &where, &self);
    call_sync(o, check);
    af_iso_scope_value(f, &self, result);
    af_iso_close(f, &self);
    af_load(o->m, o->t, 0, result, 8);
    af_load(o->m, o->t, 1, af_at(result, 8), 8);
    af_return(f);

    af_place(f, failed);
    af_iso_left(&where);
    af_iso_hop(f, &where, &self);
    call_sync(o, check);
    af_iso_close(f, &self);
    af_load(o->m, o->t, 20, error, 8);
    af_throw(f);
    assert(af_end(f));
}

static void call_symbol(AfFunc *f, const AfIsoScope *scope, const char *symbol, bool implicit) {
    AfCall call;
    af_call_begin(f, &call, (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = symbol, .results = AF_RESULTS(1, 0) });
    af_iso_pass(f, scope, 0, implicit);
    af_call_end(f, &call);
}

/* func(inner, check) async -> Int: await a nonsending function, which comes back to our
 * executor, then a function with an isolated parameter, which does not. */
static void chain(Out *o, const char *symbol, AfIso iso, int words) {
    AfFunc *f = start(o, symbol, false);
    bool closure = iso.kind == AF_ISO_CALLER;
    AfMem value = keep(f, 0, words), inner = closure ? keep(f, words, 2) : value;
    AfMem check = keep(f, words + (closure ? 2 : 0), 2), first = af_slot(f, 8, 8), second = af_slot(f, 8, 8);
    if (words) iso.value = value;
    AfIsoWhere where = {0};
    AfIsoScope self;
    af_iso_open(f, &where, &self, iso, true);
    af_iso_hop(f, &where, &self);
    if (closure) {
        AfCall call;
        af_call_begin(f, &call, (AfCallee){ .kind = AF_CALLEE_CLOSURE, .mem = inner });
        af_iso_pass(f, &self, 0, true);
        /* Callees have to cope with the flags in bits 60 and 61 of the second word. */
        word(o, 0xB2440421u);           /* orr x1, x1, #3 << 60 */
        af_call_end(f, &call);
    } else {
        call_symbol(f, &self, "_client_nonsendingTu", true);
    }
    af_store(o->m, o->t, 0, first, 8);
    size_t before = here(o);
    af_iso_hop(f, &where, &self);
    assert(here(o) == before);
    call_sync(o, check);
    call_symbol(f, &self, "_client_isolatedTu", false);
    af_iso_left(&where);
    af_store(o->m, o->t, 0, second, 8);
    af_iso_hop(f, &where, &self);
    af_iso_close(f, &self);
    af_load(o->m, o->t, 0, first, 8);
    af_load(o->m, o->t, 1, second, 8);
    word(o, 0x8B010000u);               /* add x0, x0, x1 */
    af_return(f);
    assert(af_end(f));
}

/* A nonsending function that hands its isolation on with the flag bits set. The callee
 * returns to our executor, so nothing here has to hop. */
static void tagged(Out *o) {
    AfFunc *f = start(o, "_ar_tagged", true);
    AfMem value = keep(f, 0, 2), rest = keep(f, 2, 4), result = af_slot(f, 16, 8), error = af_slot(f, 8, 8);
    AfBlock failed = af_block(f);
    AfIsoWhere where = {0};
    AfIsoScope self;
    AfCall call;
    af_iso_open(f, &where, &self, (AfIso){ .kind = AF_ISO_CALLER, .value = value }, true);
    af_call_begin(f, &call, (AfCallee){ .kind = AF_CALLEE_SYMBOL, .symbol = "_ar_nonsendingTu", .throws = true });
    af_iso_pass(f, &self, 0, true);
    word(o, 0xB2440421u);               /* orr x1, x1, #3 << 60 */
    for (int i = 0; i < 4; ++i) af_load(o->m, o->t, 2 + i, af_at(rest, (uint32_t)i * 8), 8);
    af_call_end(f, &call);
    af_store(o->m, o->t, 0, result, 8);
    af_store(o->m, o->t, 1, af_at(result, 8), 8);
    af_store(o->m, o->t, 20, error, 8);
    af_branch_zero(f, 20, true, false, failed);
    af_iso_hop(f, &where, &self);
    af_load(o->m, o->t, 0, result, 8);
    af_load(o->m, o->t, 1, af_at(result, 8), 8);
    af_return(f);
    af_place(f, failed);
    af_load(o->m, o->t, 20, error, 8);
    af_throw(f);
    assert(af_end(f));
}

/* func(a, b, rounds, onA, onB) async -> Int, isolated to a: onA, then rounds times onB
 * and onA. Every way into the loop head is on a. */
static void ping(Out *o) {
    AfFunc *f = start(o, "_ar_ping", false);
    AfMem a = keep(f, 0, 1), b = keep(f, 1, 1), rounds = keep(f, 2, 1), on_a = keep(f, 3, 2);
    AfMem on_b = keep(f, 5, 2), count = af_slot(f, 8, 8);
    af_store(o->m, o->t, 31, count, 8);
    AfIsoWhere where = {0};
    AfIsoScope home, other;
    af_iso_open(f, &where, &home, counter(a), false);
    af_iso_open(f, &where, &other, counter(b), false);
    af_iso_hop(f, &where, &home);
    AfBlock head = af_block(f), done = af_block(f);
    af_place(f, head);
    where.on = &home;
    call_sync(o, on_a);
    af_load(o->m, o->t, 0, count, 8);
    af_load(o->m, o->t, 1, rounds, 8);
    word(o, 0xEB01001Fu);               /* cmp x0, x1 */
    af_branch_cond(f, 0, done);
    word(o, me_add_imm(0, 0, 1));
    af_store(o->m, o->t, 0, count, 8);
    af_iso_hop(f, &where, &other);
    call_sync(o, on_b);
    af_iso_hop(f, &where, &home);
    af_jump(f, head);
    af_place(f, done);
    af_iso_close(f, &other);
    af_iso_close(f, &home);
    af_load(o->m, o->t, 0, count, 8);
    af_return(f);
    assert(af_end(f));
}

/* func(@isolated(any) () -> Int, here) async -> Int */
static void call_any(Out *o) {
    AfFunc *f = start(o, "_ar_call_any", false);
    AfMem function = keep(f, 0, 2), back = keep(f, 2, 2), result = af_slot(f, 8, 8);
    AfIsoWhere where = {0};
    AfIsoScope home, target;
    af_iso_open(f, &where, &home, (AfIso){ .kind = AF_ISO_NONE }, false);
    af_iso_open(f, &where, &target, (AfIso){ .kind = AF_ISO_FUNCTION, .value = function }, false);
    af_iso_hop(f, &where, &target);
    call_sync(o, function);
    af_store(o->m, o->t, 0, result, 8);
    af_iso_hop(f, &where, &home);
    call_sync(o, back);
    af_load(o->m, o->t, 0, result, 8);
    af_return(f);
    assert(af_end(f));
}

/* func(body) async throws -> T, with T generic or Int. */
static void main_run(Out *o, const char *symbol, bool generic) {
    AfFunc *f = start(o, symbol, true);
    int first = generic ? 1 : 0;        /* the generic result address comes first */
    AfMem out = generic ? keep(f, 0, 1) : af_slot(f, 8, 8), body = keep(f, first, 2);
    AfMem error = af_slot(f, 8, 8);
    CgAbiType integer = cg_abi_type_prim(CG_ABI_INT);
    /* The body is generic either way, so its result is always indirect. */
    AfType type = { .abi = generic ? NULL : &integer, .meta = stored(keep(f, first + 2, 1)) };
    AfBlock failed = af_block(f);
    af_iso_main_run(f, body, type, out);
    af_store(o->m, o->t, 20, error, 8);
    af_branch_zero(f, 20, true, false, failed);
    if (!generic) af_load(o->m, o->t, 0, out, 8);
    af_return(f);
    af_place(f, failed);
    af_load(o->m, o->t, 20, error, 8);
    af_throw(f);
    assert(af_end(f));
}

/* ---- Synchronous functions ---- */

enum { FRAME = 160 };
static AfMem local(uint32_t off) { return (AfMem){ 31, off }; }

/* Arguments x0-x5 are saved at 0, x8 at 48, scratch is at 64. */
static void enter(Out *o, const char *symbol) {
    cg_emit_align_text(&o->mod);
    me_def_here(o->m, symbol, o->t, true, false, false);
    word(o, me_sub_imm(31, 31, FRAME));
    word(o, 0xA9097BFDu);               /* stp x29, x30, [sp, #144] */
    word(o, me_add_imm(29, 31, 144));
    for (int i = 0; i < 6; ++i) af_store(o->m, o->t, i, local((uint32_t)i * 8), 8);
    af_store(o->m, o->t, 8, local(48), 8);
    af_store(o->m, o->t, 20, local(56), 8);
}
static void leave(Out *o) {
    af_load(o->m, o->t, 20, local(56), 8);
    word(o, 0xA9497BFDu);               /* ldp x29, x30, [sp, #144] */
    word(o, me_add_imm(31, 31, FRAME));
    word(o, 0xD65F03C0u);
}

static const AfIsoSource source = { "Client/Client.swift", 77 };

static AfIso generic(uint32_t type) {
    return (AfIso){ .kind = AF_ISO_ACTOR, .value = local(0), .type = stored(local(type)),
                    .witness = stored(local(type + 8)) };
}

static void value(Out *o, const char *symbol, AfIso iso) {
    enter(o, symbol);
    af_iso_value(o->m, o->t, iso, local(64));
    af_load(o->m, o->t, 0, local(64), 8);
    af_load(o->m, o->t, 1, local(72), 8);
    leave(o);
}

static void check(Out *o, const char *symbol, AfIso iso) {
    enter(o, symbol);
    af_iso_check(&o->a, iso, source, local(64));
    leave(o);
}

static void require(Out *o, const char *symbol, AfIso iso, bool debug_only, const AfMem *message) {
    enter(o, symbol);
    af_iso_precondition(&o->a, iso, debug_only, message, source, local(64));
    leave(o);
}

/* func([actor,] body) throws -> T: the result address is in x8, metadata comes last. */
static void assume(Out *o, const char *symbol, AfIso iso, uint32_t body, uint32_t type) {
    enter(o, symbol);
    af_iso_assume(&o->a, iso, local(body), (AfType){ .meta = stored(local(type)) }, local(48),
                  source, local(64));
    leave(o);
}

/* The isolated part: check, then let the class's own deinit do the rest. */
static void deinit(Out *o, const char *symbol, const char *work, const char *original, AfIso iso) {
    cg_emit_align_text(&o->mod);
    me_def_here(o->m, work, o->t, false, false, false);
    word(o, 0xD10103FFu);               /* sub sp, sp, #64 */
    word(o, 0xA9037BFDu);               /* stp x29, x30, [sp, #48] */
    word(o, me_add_imm(29, 31, 48));
    af_store(o->m, o->t, 20, local(40), 8);
    af_store(o->m, o->t, 0, local(32), 8);
    AfIso self = iso;
    self.value = local(32);
    af_iso_check(&o->a, self, source, local(0));
    af_load(o->m, o->t, 20, local(32), 8);
    me_emit_bl(o->m, o->t, original);
    af_load(o->m, o->t, 20, local(40), 8);
    word(o, 0xA9437BFDu);
    word(o, 0x910103FFu);
    word(o, 0xD65F03C0u);
    af_iso_deinit(&o->a, symbol, AF_PUBLIC, iso, work);
}

static void open_out(Out *o, bool poison) {
    memset(o, 0, sizeof(*o));
    cg_mod_init(&o->mod, "Emitted");
    o->m = &o->mod.me;
    af_module_init(&o->a, &o->mod);
    o->a.poison = poison;
    o->t = o->a.text;
}
static void close_out(Out *o) {
    af_module_free(&o->a);
    cg_mod_free(&o->mod);
}

static void emit(const char *path, bool poison) {
    static Out o;
    open_out(&o, poison);
    AfMem none = {0};
    AfIso any = { .kind = AF_ISO_ANY }, optional = { .kind = AF_ISO_OPTIONAL },
          caller = { .kind = AF_ISO_CALLER };
    visit(&o, "_ar_visit_main", af_iso_main(), 0, false);
    visit(&o, "_ar_visit_g", global(false), 0, false);
    visit(&o, "_ar_visit_g_address", global(true), 0, false);
    visit(&o, "_ar_visit_default", counter(none), 1, false);
    visit(&o, "_ar_visit_custom", custom(none), 1, false);
    visit(&o, "_ar_visit_generic", (AfIso){ .kind = AF_ISO_ACTOR }, 1, true);
    visit(&o, "_ar_visit_any", any, 2, false);
    visit(&o, "_ar_visit_optional", optional, 2, false);
    isolated(&o, "_ar_isolated", optional, 2);
    isolated(&o, "_ar_isolated_counter", counter(none), 1);
    isolated(&o, "_ar_isolated_main", af_iso_main(), 0);
    isolated(&o, "_ar_nonsending", caller, 2);
    chain(&o, "_ar_chain", caller, 2);
    chain(&o, "_ar_main_chain", af_iso_main(), 0);
    call_any(&o);
    ping(&o);
    tagged(&o);
    main_run(&o, "_ar_main_run", true);
    main_run(&o, "_ar_main_run_int", false);

    value(&o, "_ar_isolation_of", (AfIso){ .kind = AF_ISO_FUNCTION, .value = local(0) });
    value(&o, "_ar_value_main", af_iso_main());
    value(&o, "_ar_value_g", global(false));
    value(&o, "_ar_value_none", (AfIso){ .kind = AF_ISO_NONE });
    value(&o, "_ar_value_counter", counter(local(0)));
    any.value = local(0);
    check(&o, "_ar_check_main", af_iso_main());
    check(&o, "_ar_check_g", global(true));
    check(&o, "_ar_check_default", counter(local(0)));
    check(&o, "_ar_check_generic", generic(8));
    check(&o, "_ar_check_any", any);
    optional.value = local(0);
    check(&o, "_ar_check_optional", optional);
    check(&o, "_ar_check_function", (AfIso){ .kind = AF_ISO_FUNCTION, .value = local(0) });
    AfMem message = local(8);
    require(&o, "_ar_require_main", af_iso_main(), false, NULL);
    require(&o, "_ar_require_generic", generic(24), false, &message);
    require(&o, "_ar_assert_any", any, true, NULL);
    assume(&o, "_ar_assume_main", af_iso_main(), 0, 16);
    /* Generic arguments: A, T, then A: Actor. */
    AfIso split = generic(24);
    split.witness = stored(local(40));
    assume(&o, "_ar_assume_generic", split, 8, 32);
    assume(&o, "_ar_assume_any", any, 16, 40);
    assume(&o, "_ar_assume_g", global(false), 0, 16);

    deinit(&o, "_ar_deinit_main", "_work_main", "_$s6Client10MainDeinitCfD", af_iso_main());
    deinit(&o, "_ar_deinit_g", "_work_g", "_$s6Client7GDeinitCfD", global(true));
    AfIso self = counter(none);
    self.type = accessor("_$s6Client11ActorDeinitCMa");
    deinit(&o, "_ar_deinit_actor", "_work_actor", "_$s6Client11ActorDeinitCfD", self);
    self = custom(none);
    self.type = accessor("_$s6Client12CustomDeinitCMa");
    self.witness = accessor("_client_custom_deinit_witness");
    deinit(&o, "_ar_deinit_custom", "_work_custom", "_$s6Client12CustomDeinitCfD", self);
    /* func(index) -> the address of a deinit */
    cg_emit_align_text(&o.mod);
    me_def_here(o.m, "_ar_symbol", o.t, true, false, false);
    static const char *const deinits[] = {
        "_ar_deinit_main", "_ar_deinit_g", "_ar_deinit_actor", "_ar_deinit_custom"
    };
    for (unsigned i = 0; i < 4; ++i) {
        me_emit_adr_sym(o.m, o.t, 9, deinits[i]);
        word(&o, 0xF100001Fu | i << 10);    /* cmp x0, #i */
        word(&o, 0x9A880128u);              /* csel x8, x9, x8, eq */
    }
    word(&o, me_mov_x(0, 8));
    word(&o, 0xD65F03C0u);

    af_module_finish(&o.a);
    if (!me_ok(o.m)) fprintf(stderr, "emit: %s\n", me_error(o.m));
    assert(me_ok(o.m));
    assert(cg_mod_write_obj(&o.mod, path, CG_PLAT_MACOS));
    close_out(&o);
}

/* ---- Refusals ---- */

static void refused(const char *what, void (*body)(Out *)) {
    static Out o;
    open_out(&o, false);
    body(&o);
    if (me_ok(o.m)) fprintf(stderr, "not refused: %s\n", what);
    assert(!me_ok(o.m));
    if (o.a.open) af_end(o.a.open);
    close_out(&o);
}
static void bad_scope(Out *o, AfIso iso) {
    AfFunc *f = start(o, "_bad", false);
    AfIsoWhere where = {0};
    AfIsoScope scope;
    af_iso_open(f, &where, &scope, iso, false);
}
static void bad_default(Out *o) {
    bad_scope(o, (AfIso){ .kind = AF_ISO_ANY, .value = { 22, 16 }, .default_actor = true });
}
static void bad_witness(Out *o) { bad_scope(o, (AfIso){ .kind = AF_ISO_ACTOR, .value = { 22, 16 } }); }
static void bad_shared(Out *o) { bad_scope(o, (AfIso){ .kind = AF_ISO_GLOBAL, .default_actor = true }); }
static void bad_kind(Out *o) { bad_scope(o, (AfIso){ .kind = (AfIsoKind)99 }); }
static void bad_base(Out *o) { bad_scope(o, (AfIso){ .kind = AF_ISO_ANY, .value = { 3, 0 } }); }
static void bad_value(Out *o) {
    AfFunc *f = start(o, "_bad", false);
    AfIsoWhere where = {0};
    AfIsoScope scope;
    af_iso_open(f, &where, &scope, counter(keep(f, 0, 1)), false);
    assert(me_ok(o->m));
    af_iso_pass(f, &scope, 0, true);
}
static void bad_open(Out *o) {
    AfFunc *f = start(o, "_bad", false);
    AfIsoWhere where = {0};
    AfIsoScope scope = {0};
    af_iso_hop(f, &where, &scope);
}
static void bad_register(Out *o) {
    AfFunc *f = start(o, "_bad", false);
    AfIsoWhere where = {0};
    AfIsoScope scope;
    af_iso_open(f, &where, &scope, af_iso_main(), true);
    assert(me_ok(o->m));
    af_iso_pass(f, &scope, 7, true);
}
static void bad_file(Out *o) { af_iso_check(&o->a, af_iso_main(), (AfIsoSource){0}, local(0)); }
static void bad_assume(Out *o) {
    af_iso_assume(&o->a, (AfIso){ .kind = AF_ISO_NONE }, local(0),
                  (AfType){ .meta = { .symbol = "_$sSiN" } }, local(16), source, local(32));
}
static void bad_deinit(Out *o) {
    af_iso_deinit(&o->a, "_bad", AF_LOCAL, (AfIso){ .kind = AF_ISO_NONE }, "_work");
}
static void bad_run(Out *o) {
    AfFunc *f = start(o, "_bad", true);
    af_iso_main_run(f, local(0), (AfType){ .meta = { .symbol = "_$sSiN" } }, af_slot(f, 8, 8));
}

static void test_refusals(void) {
    refused("default executor of an unknown actor", bad_default);
    refused("actor without a witness", bad_witness);
    refused("global actor without an instance", bad_shared);
    refused("unknown isolation", bad_kind);
    refused("operand in a clobbered register", bad_base);
    refused("value of a scope without one", bad_value);
    refused("hop to a scope that is not open", bad_open);
    refused("isolation in x7 and x8", bad_register);
    refused("check without a file", bad_file);
    refused("assumeIsolated without an actor", bad_assume);
    refused("deinit without an actor", bad_deinit);
    refused("operands that do not survive", bad_run);

    /* No code for no isolation, and one copy of a file name. */
    static Out o;
    open_out(&o, false);
    af_iso_check(&o.a, (AfIso){ .kind = AF_ISO_NONE }, source, local(0));
    assert(me_ok(o.m) && !here(&o));
    af_iso_check(&o.a, af_iso_main(), source, local(0));
    size_t strings = o.m->secs[o.mod.secs.cstring].len;
    af_iso_check(&o.a, af_iso_main(), source, local(0));
    assert(me_ok(o.m) && o.m->secs[o.mod.secs.cstring].len == strings);
    close_out(&o);
}

/* ---- Build and run ---- */

/* Every build runs all parts at once. At most six programs run side by side. */
static const char script[] =
    "set -u\n"
    "run() { perl -e 'alarm 20; exec @ARGV' \"$@\"; }\n"
    "build() { swiftc -swift-version 6 -suppress-warnings -parse-as-library -module-name Client \"${@:3}\" Client.swift $2 -o $1 2> $1.log || { cat $1.log; exit 1; }; }\n"
    "one() { export ROUNDS=${3:-60}; { run ./$1 $2 > $1.$2.out 2>&1; } 2> /dev/null || { echo \"FAILED $1 $2\"; tail -5 $1.$2.out; }; }\n"
    "build none plain.o -Onone & build none_poison poison.o -Onone &\n"
    "build opt plain.o -O & build opt_poison poison.o -O &\n"
    "build tsan plain.o -Onone -sanitize=thread & build tsan_opt poison.o -O -sanitize=thread &\n"
    "wait\n"
    "for b in none none_poison opt opt_poison tsan tsan_opt; do test -x $b || { echo FAILED build $b; exit 1; }; done\n"
    "for b in none none_poison opt opt_poison; do\n"
    "  one $b visits & one $b isolated & one $b functions & one $b checks & wait\n"
    "  one $b run & one $b races & one $b reentrancy & one $b deinit & one $b ping 200 & wait\n"
    "done\n"
    "export TSAN_OPTIONS=halt_on_error=1\n"
    "for b in tsan tsan_opt; do one $b visits 20 & one $b isolated 20 & one $b races 30 & one $b reentrancy 20 & one $b deinit 20 & one $b run 20 & wait; done\n"
    "run ./tsan racy > racy.out 2>&1 && echo 'FAILED: the race detector is blind'\n"
    "grep -q 'ThreadSanitizer: .* race' racy.out || { echo 'FAILED: no race reported in the control'; head -20 racy.out; }\n"
    "for b in none opt_poison; do ( ROUNDS=10 run leaks -quiet -atExit -- ./$b all > $b.leaks 2>&1; grep -q ' 0 leaks for 0 total leaked bytes' $b.leaks && grep -q 'ok all' $b.leaks || { echo \"FAILED leaks $b\"; tail -20 $b.leaks; } ) & done; wait\n"
    "for b in none opt; do\n"
    "  for c in check_main check_g check_default check_generic check_custom check_any check_optional check_function; do\n"
    "    ( run ./$b fail $c > $b.$c 2>&1 && echo \"FAILED: $b $c did not stop\"; grep -q passed $b.$c && echo \"FAILED: $b $c went on\" ) &\n"
    "  done; wait\n"
    "  for c in require_main require_generic assume_main assume_generic assert_any; do\n"
    "    ( for k in $c ${c}_swift; do run ./$b fail $k > $b.$k 2>&1; echo \"status $?\" >> $b.$k; done\n"
    "      for k in $c ${c}_swift; do grep -E 'Fatal|passed|status' $b.$k | sed -E 's/0x[0-9a-f]+/ADDR/g' > $b.$k.cmp; done\n"
    "      cmp $b.$c.cmp $b.${c}_swift.cmp || { echo \"FAILED: $b $c differs\"; cat $b.$c.cmp $b.${c}_swift.cmp; } ) &\n"
    "  done; wait\n"
    "done\n"
    "echo finished\n";

int main(int argc, char **argv) {
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    assert(argc == 1 || emit_only);
    char temp[] = "async_actor.XXXXXX";
    assert(mkdtemp(temp) && chdir(temp) == 0);
    test_refusals();
    emit("plain.o", false);
    emit("poison.o", true);
    if (!emit_only) {
        FILE *f = fopen("Client.swift", "w");
        assert(f);
        for (size_t i = 0; i < sizeof(client) / sizeof(client[0]); ++i)
            assert(fputs(client[i], f) >= 0);
        assert(!fclose(f));
        f = fopen("run.sh", "w");
        assert(f && fputs(script, f) >= 0 && !fclose(f));
        FILE *run = popen("bash run.sh 2>&1", "r");
        assert(run);
        char line[1024];
        bool failed = false, finished = false;
        while (fgets(line, sizeof(line), run)) {
            if (strstr(line, "FAILED")) failed = true;
            if (!strcmp(line, "finished\n")) finished = true;
            else fputs(line, stdout);
        }
        assert(pclose(run) == 0 && finished && !failed);
    }
    if (!getenv("KEEP")) {
        assert(chdir("..") == 0);
        char command[64];
        snprintf(command, sizeof(command), "rm -rf %s", temp);
        assert(system(command) == 0);
    }
    puts(emit_only ? "async actor: emitted" : "async actor: all passed");
    return 0;
}
