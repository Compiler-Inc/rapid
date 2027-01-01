// Calls every probe with random options and results and prints what it sees. The same output is expected whoever wrote
// the probes. usage: client SEED ROUNDS
import _Concurrency
import Builtin
import Dispatch
import Darwin
import ObjectiveC

public final class Object { public let n: Int; public init(_ n: Int) { self.n = n; count(1) }; deinit { count(-1) } }
public struct Big { public var a: String, b: Int, c: Object, d: Int }
/// Objective-C knows its weak references by their address, so moving one takes more than its bits.
public final class Kept: NSObject { let n = 77 }
public struct Frail { public weak var object: Kept?; public var n: Int }
struct Stop: Error { let object: Object }
struct Exec: Equatable {
  var bits: Builtin.Executor?
  var words: (UInt, UInt) { unsafeBitCast(self, to: (UInt, UInt).self) }
  static func == (a: Exec, b: Exec) -> Bool { a.words == b.words }
}
struct Made { var task: Builtin.NativeObject; var context: Builtin.RawPointer }
let none = Exec(bits: nil)

nonisolated(unsafe) var alive = 0
nonisolated(unsafe) let lock = { let l = UnsafeMutablePointer<os_unfair_lock>.allocate(capacity: 1); l.initialize(to: .init()); return l }()
func count(_ by: Int) { os_unfair_lock_lock(lock); alive += by; os_unfair_lock_unlock(lock) }

@_silgen_name("record_name") func recordName(_ bits: UInt, _ name: UnsafePointer<CChar>)
@_silgen_name("record_forget") func recordForget()
@_silgen_name("record_start") func recordStart(_ how: Int32)
@_silgen_name("record_text") func recordText() -> UnsafePointer<CChar>
@_silgen_name("record_calls") func recordCalls(_ which: Int32) -> Int

typealias Create<T> = (Int, Exec, UnsafeRawPointer?, Exec, __owned (any TaskExecutor)?, UnsafePointer<UInt8>?, __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_create") func create<T>(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_create_Int") func create_Int<T>(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_create_String") func create_String<T>(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_create_Big") func create_Big<T>(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_create_Object") func create_Object<T>(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_create_Frail") func create_Frail<T>(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_create_Void") func create_Void<T>(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T) -> Made
@_silgen_name("t_resume") func resume<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_throwing") func resumeThrowing<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_local") func local<T>(_ key: Builtin.RawPointer, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_Int") func resume_Int<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_throwing_Int") func resumeThrowing_Int<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_local_Int") func local_Int<T>(_ key: Builtin.RawPointer, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_String") func resume_String<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_throwing_String") func resumeThrowing_String<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_local_String") func local_String<T>(_ key: Builtin.RawPointer, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_Big") func resume_Big<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_throwing_Big") func resumeThrowing_Big<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_local_Big") func local_Big<T>(_ key: Builtin.RawPointer, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_Object") func resume_Object<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_throwing_Object") func resumeThrowing_Object<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_local_Object") func local_Object<T>(_ key: Builtin.RawPointer, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_Frail") func resume_Frail<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_resume_throwing_Frail") func resumeThrowing_Frail<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_local_Frail") func local_Frail<T>(_ key: Builtin.RawPointer, _ v: UnsafeMutablePointer<T>)
@_silgen_name("t_discard") func discard(_ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec,
  _ owned: __owned (any TaskExecutor)?, _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> Void) -> Made
@_silgen_name("t_resume_error") func resumeError(_ c: Builtin.RawUnsafeContinuation, _ e: __owned any Error)
@_silgen_name("t_cancel") func cancel(_ f: () -> Void)
@_silgen_name("t_escalate") func escalate(_ f: (UInt8, UInt8) -> Void)
@_silgen_name("t_shield") func shield() -> Bool
@_silgen_name("t_main") func mainExecutor() -> Exec
@_silgen_name("t_default") func plain(_ a: Room) -> Exec
@_silgen_name("t_ordinary") func ordinary<E: SerialExecutor>(_ a: E) -> Exec
@_silgen_name("t_complex") func complex<E: SerialExecutor>(_ a: E) -> Exec
@_silgen_name("t_task_executor") func taskExecutor<E: TaskExecutor>(_ a: E) -> Exec

nonisolated(unsafe) var atInside: () -> Void = {}
@_silgen_name("t_inside") public func inside() { atInside() }

actor Room {}
final class Runner: TaskExecutor, SerialExecutor {
  let queue = DispatchQueue(label: "runner")
  func enqueue(_ job: UnownedJob) {
    let me = asUnownedTaskExecutor()
    queue.async { job.runSynchronously(on: me) }
  }
  func asUnownedTaskExecutor() -> UnownedTaskExecutor { UnownedTaskExecutor(ordinary: self) }
  func asUnownedSerialExecutor() -> UnownedSerialExecutor { UnownedSerialExecutor(ordinary: self) }
}

nonisolated(unsafe) var seed: UInt32 = 1
func random(_ n: Int) -> Int { seed = seed &* 1103515245 &+ 12345; return Int(seed >> 16) % n }

func words<T>(_ x: T) -> [UInt] {
  var x = x
  return withUnsafeBytes(of: &x) { p in (0..<MemoryLayout<T>.size / 8).map { p.load(fromByteOffset: 8 * $0, as: UInt.self) } }
}
func named<R>(_ name: String?, _ body: (UnsafePointer<UInt8>?) -> R) -> R {
  guard let name else { return body(nil) }
  return (Array(name.utf8) + [0]).withUnsafeBufferPointer { body($0.baseAddress) }
}
func say(_ what: Any...) { print(what.map { "\($0)" }.joined(separator: " ")) }

let shared = Runner()
let runnerExec = unsafeBitCast(shared.asUnownedTaskExecutor(), to: Exec.self)

/// All combinations of options, without the runtime: they are only written down.
func dry<T>(_ label: String, _ make: Create<T>, _ value: @escaping () -> T, _ metadata: UInt) {
  for mask in 0..<32 {
    recordForget()
    let object = Object(mask), flags = random(1 << 17)
    let op: () async throws -> T = { count(object.n - object.n); return value() }
    let serial = mask & 1 != 0 ? Exec(bits: Builtin.buildMainActorExecutorRef()) : none
    let group = mask & 2 != 0 ? UnsafeRawPointer(bitPattern: 0x5550 + random(100) * 16) : nil
    let first = mask & 4 != 0 ? runnerExec : none
    let fresh = Runner(), owned: (any TaskExecutor)? = mask & 8 != 0 ? fresh : nil
    recordName(serial.words.0, "main"); recordName(words(shared)[0], "shared"); recordName(words(fresh)[0], "fresh")
    recordName(runnerExec.words.1, "table"); recordName(metadata, "type")
    if let owned { recordName(words(owned)[1], "table") }
    let before = retains(fresh)
    named(mask & 16 != 0 ? "task \(mask)" : nil) { name in
      if let name { recordName(UInt(bitPattern: name), "name") }
      recordStart(2)
      let made = make(flags, serial, group, first, owned, name, op)
      say(label, mask, String(cString: recordText()), UInt(bitPattern: UnsafeRawPointer(made.context)) == 0x1234)
    }
    say(" retains", retains(fresh) - before)
  }
}
func retains(_ x: AnyObject) -> Int { Int(_getRetainCount(x)) }

func about(_ round: Int) -> String {
  withUnsafeCurrentTask { t in
    let on = t!.unownedTaskExecutor.map { unsafeBitCast($0, to: Exec.self) == runnerExec ? "shared" : "other" } ?? "-"
    return "\(round) name \(Task.name ?? "-") priority \(Task.basePriority!.rawValue) runs on \(on) main \(pthread_main_np())"
  }
}

func live<T>(_ label: String, _ make: Create<T>, _ value: @escaping (Int) -> T, _ show: @escaping (T) -> String, _ round: Int) async {
  let fails = random(3) == 0, object = Object(round)
  let op: () async throws -> T = {
    say(" in", about(object.n))
    await Task.yield()
    say(" later", about(object.n))
    if fails { throw Stop(object: object) }
    return value(round)
  }
  let mask = random(16), flags = [0x9, 0x11, 0x15, 0x19][random(4)] | 0x1000 | (random(2) << 10)
  let serial = mask & 1 != 0 ? Exec(bits: Builtin.buildMainActorExecutorRef()) : none
  let kind = (mask >> 1) & 3
  let made = named(mask & 8 != 0 ? "task \(round)" : nil) { name in
    make(flags, serial, nil, kind == 1 ? runnerExec : none, kind == 2 ? Runner() : nil, name, op)
  }
  let task = unsafeBitCast(made.task, to: Task<T, any Error>.self)
  do { say(label, mask, show(try await task.value)) } catch { say(label, mask, "error", (error as! Stop).object.n) }
}

func inGroup(_ round: Int) async {
  let sum = await withTaskGroup(of: Int.self) { g in
    let raw = unsafeBitCast(g, to: UnsafeRawPointer.self)
    for i in 0..<(1 + random(5)) {
      let object = Object(i * round)
      _ = named(random(2) == 0 ? "child" : nil) { create_Int(0x3119, none, raw, random(2) == 0 ? runnerExec : none, nil, $0) { object.n } }
      _ = create(0x3119, none, raw, none, nil, nil) { object.n + 1 }
    }
    return await g.reduce(0, +)
  }
  say("group", round, sum)
  let seen = Object(0)
  do {
    try await withThrowingDiscardingTaskGroup { g in
      let raw = unsafeBitCast(g, to: UnsafeRawPointer.self)
      for i in 0..<(1 + random(5)) {
        _ = discard(0x7119, none, raw, none, i % 2 == 0 ? Runner() : nil, nil) { if i == 3 { throw Stop(object: seen) } }
      }
    }
    say("discarding", round)
  } catch { say("discarding", round, (error as! Stop).object === seen) }
}

func continuation<T>(_ label: String, _ one: @escaping (Builtin.RawUnsafeContinuation, UnsafeMutablePointer<T>) -> Void,
                     _ two: @escaping (Builtin.RawUnsafeContinuation, UnsafeMutablePointer<T>) -> Void,
                     _ value: @escaping (Int) -> T, _ show: (T) -> String, _ round: Int) async {
  func give(_ c: Builtin.RawUnsafeContinuation, _ f: @escaping (Builtin.RawUnsafeContinuation, UnsafeMutablePointer<T>) -> Void) {
    let p = UnsafeMutablePointer<T>.allocate(capacity: 1)
    p.initialize(to: value(round))
    f(c, p)
    p.deallocate()
  }
  let early = random(2) == 0
  let a: T = await withUnsafeContinuation { c in
    let raw = unsafeBitCast(c, to: Builtin.RawUnsafeContinuation.self)
    if early { give(raw, one) } else { DispatchQueue.global().async { give(raw, one) } }
  }
  say(label, "continuation", show(a))
  for fails in [false, true] {
    do {
      let b: T = try await withUnsafeThrowingContinuation { c in
        let raw = unsafeBitCast(c, to: Builtin.RawUnsafeContinuation.self)
        let go = { if fails { resumeError(raw, Stop(object: Object(round))) } else { give(raw, two) } }
        if early { go() } else { DispatchQueue.global().async(execute: go) }
      }
      say(label, "throwing", show(b))
    } catch { say(label, "error", (error as! Stop).object.n) }
  }
}

/// A weak reference that came through a continuation notices the end of its object.
func weakly(_ label: String, _ give: @escaping (Builtin.RawUnsafeContinuation, UnsafeMutablePointer<Frail>) -> Void) async {
  nonisolated(unsafe) var kept: Kept? = Kept()
  let frail: Frail = await withUnsafeContinuation { c in
    let p = UnsafeMutablePointer<Frail>.allocate(capacity: 1)
    p.initialize(to: Frail(object: kept, n: 1))
    give(unsafeBitCast(c, to: Builtin.RawUnsafeContinuation.self), p)
    p.deallocate()
  }
  let before = frail.object != nil
  withExtendedLifetime(kept) {}
  kept = nil
  say(label, "weak", before, frail.object == nil)
}

enum Local { @TaskLocal static var int = 0; @TaskLocal static var string = ""; @TaskLocal static var big: Big? = nil
  @TaskLocal static var object: Object? = nil; @TaskLocal static var frail: Frail? = nil }
func key<T>(_ local: TaskLocal<T>) -> Builtin.RawPointer { Builtin.bridgeToRawPointer(local) }
func bound<T>(_ label: String, _ f: (Builtin.RawPointer, UnsafeMutablePointer<T>) -> Void, _ k: TaskLocal<T>, _ v: T, _ show: @escaping (T) -> String) {
  let p = UnsafeMutablePointer<T>.allocate(capacity: 1)
  p.initialize(to: v)
  atInside = { say(label, "local", show(k.get())) }
  f(key(k), p)
  p.deallocate()
  say(label, "local after", show(k.get()))
}

// Given up at the end: `leaks` does not find the way from an object to what its weak references share.
nonisolated(unsafe) var keeper: Kept? = Kept()
func showInt(_ x: Int) -> String { "\(x)" }
func showString(_ x: String) -> String { x }
func showBig(_ x: Big) -> String { "\(x.a) \(x.b) \(x.c.n) \(x.d)" }
func showObject(_ x: Object) -> String { "object \(x.n)" }
func showFrail(_ x: Frail) -> String { "frail \(x.object?.n ?? -1) \(x.n)" }
func makeInt(_ n: Int) -> Int { n * 0x1_0000_0001 }
func makeString(_ n: Int) -> String { "a string that is long enough for the heap \(n)" }
func makeBig(_ n: Int) -> Big { Big(a: makeString(n), b: n, c: Object(n + 1), d: -n) }
func makeFrail(_ n: Int) -> Frail { Frail(object: keeper, n: n) }
func optional<T>(_ f: @escaping (T) -> String) -> (T?) -> String { { $0.map(f) ?? "nil" } }

func locals(_ n: Int) {
  bound("int", local_Int, Local.$int, n, showInt); bound("int?", local, Local.$int, n + 1, showInt)
  bound("string", local_String, Local.$string, makeString(n), showString); bound("string?", local, Local.$string, makeString(n), showString)
  bound("big?", local, Local.$big, makeBig(n), optional(showBig)); bound("frail?", local, Local.$frail, makeFrail(n), optional(showFrail))
  bound("object?", local, Local.$object, Object(n), optional(showObject))
}

func handlers(_ n: Int) async {
  let object = Object(n)
  await Task {
    atInside = { say("cancel now"); withUnsafeCurrentTask { $0!.cancel() }; say("cancelled", Task.isCancelled) }
    cancel { say("handler", object.n) }
    atInside = { say("shielded", Task.isCancelled) }
    say("shield", shield(), Task.isCancelled)
  }.value
  await withUnsafeContinuation { done in      // waiting for the value of the task would raise its priority as well
    Task(priority: .low) {
      atInside = { say("escalate now"); withUnsafeCurrentTask { $0!.escalatePriority(to: .high) } }
      escalate { say("escalated", $0, $1, object.n) }
      done.resume()
    }
  }
  await Task { atInside = {}; cancel { say("never") }; atInside = { say("open", Task.isCancelled) }; say("shield", shield()) }.value
}

func executors() {
  let room = Room(), r = Runner()
  say("main", mainExecutor() == unsafeBitCast(MainActor.sharedUnownedExecutor, to: Exec.self))
  say("default", plain(room) == unsafeBitCast(room.unownedExecutor, to: Exec.self), plain(room).words.1)
  say("ordinary", ordinary(r) == unsafeBitCast(UnownedSerialExecutor(ordinary: r), to: Exec.self), ordinary(r).words.1 & 3)
  say("complex", complex(r) == unsafeBitCast(UnownedSerialExecutor(complexEquality: r), to: Exec.self), complex(r).words.1 & 3)
  say("task", taskExecutor(r) == unsafeBitCast(UnownedTaskExecutor(ordinary: r), to: Exec.self), taskExecutor(r).words.1 & 3)
}

func type<T>(_ t: T.Type) -> UInt { unsafeBitCast(t, to: UInt.self) }

@main enum Main {
  static func main() async {
    setvbuf(stdout, nil, _IOLBF, 0)
    seed = UInt32(CommandLine.arguments[1])!
    await run(Int(CommandLine.arguments[2])!)
    keeper = nil
    usleep(20000)
    say("continuations", (0..<5).map { recordCalls($0) })
    say("alive", alive)
  }
  static func run(_ rounds: Int) async {
    executors()
    dry("int", create_Int, { 5 }, type(Int.self)); dry("int?", create, { 5 }, type(Int.self))
    dry("big", create_Big, { makeBig(1) }, type(Big.self)); dry("string?", create, { "" }, type(String.self))
    dry("void", create_Void, { }, type(Void.self)); dry("discard", discard, { }, type(Void.self))
    for n in 0..<rounds {
      switch random(8) {
      case 0: await live("int", create_Int, makeInt, showInt, n)
      case 1: await live("string", create_String, makeString, showString, n)
      case 2: await live("big", create_Big, makeBig, showBig, n)
      case 3: await live("object", create_Object, { Object($0) }, showObject, n)
      case 4: await live("frail", create_Frail, makeFrail, showFrail, n)
      case 5: await live("void", create_Void, { _ in }, { "\($0)" }, n)
      case 6: await live("big?", create, makeBig, showBig, n)
      default: await live("string?", create, makeString, showString, n)
      }
      await inGroup(n)
      await continuation("int", resume_Int, resumeThrowing_Int, makeInt, showInt, n)
      await continuation("string", resume_String, resumeThrowing_String, makeString, showString, n)
      await continuation("big", resume_Big, resumeThrowing_Big, makeBig, showBig, n)
      await continuation("object", resume_Object, resumeThrowing_Object, { Object($0) }, showObject, n)
      await continuation("frail", resume_Frail, resumeThrowing_Frail, makeFrail, showFrail, n)
      await continuation("big?", resume, resumeThrowing, makeBig, showBig, n)
      await continuation("frail?", resume, resumeThrowing, makeFrail, showFrail, n)
      await weakly("frail", resume_Frail)
      await weakly("frail?", resume)
      await Task { locals(n) }.value
      await handlers(n)
      await allWaits(n)
    }
  }
}

// ---- What waits ----

@_silgen_name("w_value") func value<T>(_ t: Task<T, Never>) async -> T
@_silgen_name("w_value_throwing") func valueThrowing<T>(_ t: Task<T, any Error>) async throws -> T
@_silgen_name("w_let") func oneLet<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_let_throwing") func oneLetThrowing<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets") func lets<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_throwing") func letsThrowing<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_wait") func wait<T>() async -> T
@_silgen_name("w_wait_throwing") func waitThrowing<T>() async throws -> T
@_silgen_name("w_value_Int") func value_Int<T>(_ t: Task<T, Never>) async -> T
@_silgen_name("w_value_throwing_Int") func valueThrowing_Int<T>(_ t: Task<T, any Error>) async throws -> T
@_silgen_name("w_let_Int") func oneLet_Int<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_let_throwing_Int") func oneLetThrowing_Int<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_Int") func lets_Int<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_throwing_Int") func letsThrowing_Int<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_wait_Int") func wait_Int<T>() async -> T
@_silgen_name("w_wait_throwing_Int") func waitThrowing_Int<T>() async throws -> T
@_silgen_name("w_value_String") func value_String<T>(_ t: Task<T, Never>) async -> T
@_silgen_name("w_value_throwing_String") func valueThrowing_String<T>(_ t: Task<T, any Error>) async throws -> T
@_silgen_name("w_let_String") func oneLet_String<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_let_throwing_String") func oneLetThrowing_String<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_String") func lets_String<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_throwing_String") func letsThrowing_String<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_wait_String") func wait_String<T>() async -> T
@_silgen_name("w_wait_throwing_String") func waitThrowing_String<T>() async throws -> T
@_silgen_name("w_value_Big") func value_Big<T>(_ t: Task<T, Never>) async -> T
@_silgen_name("w_value_throwing_Big") func valueThrowing_Big<T>(_ t: Task<T, any Error>) async throws -> T
@_silgen_name("w_let_Big") func oneLet_Big<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_let_throwing_Big") func oneLetThrowing_Big<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_Big") func lets_Big<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_throwing_Big") func letsThrowing_Big<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_wait_Big") func wait_Big<T>() async -> T
@_silgen_name("w_wait_throwing_Big") func waitThrowing_Big<T>() async throws -> T
@_silgen_name("w_value_Object") func value_Object<T>(_ t: Task<T, Never>) async -> T
@_silgen_name("w_value_throwing_Object") func valueThrowing_Object<T>(_ t: Task<T, any Error>) async throws -> T
@_silgen_name("w_let_Object") func oneLet_Object<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_let_throwing_Object") func oneLetThrowing_Object<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_Object") func lets_Object<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_throwing_Object") func letsThrowing_Object<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_wait_Object") func wait_Object<T>() async -> T
@_silgen_name("w_wait_throwing_Object") func waitThrowing_Object<T>() async throws -> T
@_silgen_name("w_value_Frail") func value_Frail<T>(_ t: Task<T, Never>) async -> T
@_silgen_name("w_value_throwing_Frail") func valueThrowing_Frail<T>(_ t: Task<T, any Error>) async throws -> T
@_silgen_name("w_let_Frail") func oneLet_Frail<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_let_throwing_Frail") func oneLetThrowing_Frail<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_Frail") func lets_Frail<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_lets_throwing_Frail") func letsThrowing_Frail<T>(_ op: @escaping () async throws -> T) async
@_silgen_name("w_wait_Frail") func wait_Frail<T>() async -> T
@_silgen_name("w_wait_throwing_Frail") func waitThrowing_Frail<T>() async throws -> T
@_silgen_name("w_group_Int") func groupInt() async
@_silgen_name("w_group_String") func groupString() async
@_silgen_name("w_discarding") func discarding(_ e: any Error) async throws
@_silgen_name("w_waits") func waits() async

nonisolated(unsafe) var toSee: (UnsafeRawPointer) -> Bool = { _ in false }
nonisolated(unsafe) var toGive: (UnsafeRawPointer) -> Void = { _ in }
nonisolated(unsafe) var toFill: (UnsafeRawPointer) -> Void = { _ in }
nonisolated(unsafe) var answers: [Bool] = []
nonisolated(unsafe) var failures: [Int] = []
@_silgen_name("t_more") public func more() -> Bool { answers.isEmpty ? false : answers.removeFirst() }
@_silgen_name("t_see") public func see(_ p: UnsafeRawPointer) -> Bool { toSee(p) }
@_silgen_name("t_failed") public func failed(_ e: __owned any Error) { failures.append((e as! Stop).object.n) }
@_silgen_name("t_give") public func give(_ c: UnsafeRawPointer) { toGive(c) }
@_silgen_name("t_fill") public func fill(_ g: UnsafeRawPointer) { toFill(g) }

func waiting<T>(_ label: String, _ make: @escaping (Int) -> T, _ show: @escaping (T) -> String, _ n: Int,
                _ value: (Task<T, Never>) async -> T, _ valueThrowing: (Task<T, any Error>) async throws -> T,
                _ lets: [(@escaping () async throws -> T) async -> Void], _ letsThrowing: [(@escaping () async throws -> T) async -> Void],
                _ wait: () async -> T, _ waitThrowing: () async throws -> T) async {
  let yields = random(3)
  let t = Task { for _ in 0..<yields { await Task.yield() }; return make(n) }
  say(label, "value", show(await value(t)), show(await value(t)))
  for fails in [false, true] {
    let t = Task { () async throws -> T in
      let object = Object(n)
      for _ in 0..<yields { await Task.yield() }
      if fails { throw Stop(object: object) }
      return make(n)
    }
    for _ in 0..<2 {
      do { say(label, "value", show(try await valueThrowing(t))) } catch { say(label, "error", (error as! Stop).object.n) }
    }
  }
  var seen = 0
  toSee = { say(label, " sees", show($0.load(as: T.self))); seen += 1; return false }
  for (k, run) in (lets + letsThrowing).enumerated() {
    let object = Object(n), fails = k >= lets.count && random(2) == 0
    answers = (0..<random(24)).map { _ in random(3) != 0 }
    let count = answers.count
    failures = []
    await run {
      for _ in 0..<yields { await Task.yield() }
      if fails { throw Stop(object: object) }
      return make(object.n)
    }
    say(label, "let", k, count, seen, failures)
  }
  func resume(_ fails: Bool, _ throwing: Bool) -> (UnsafeRawPointer) -> Void {
    let late = random(2) == 0
    return { raw in
      let go = {
        if !throwing { unsafeBitCast(raw, to: UnsafeContinuation<T, Never>.self).resume(returning: make(n)); return }
        let c = unsafeBitCast(raw, to: UnsafeContinuation<T, any Error>.self)
        if fails { c.resume(throwing: Stop(object: Object(n))) } else { c.resume(returning: make(n)) }
      }
      if late { DispatchQueue.global().async(execute: go) } else { go() }
    }
  }
  toGive = resume(false, false)
  say(label, "wait", show(await wait()))
  for fails in [false, true] {
    toGive = resume(fails, true)
    do { say(label, "wait", show(try await waitThrowing())) } catch { say(label, "wait error", (error as! Stop).object.n) }
  }
}

func groups(_ n: Int) async {
  var ints: [Int] = [], strings: [String] = []
  let plan = (0..<random(9)).map { _ in (random(4) == 0, random(3)) }
  func fill<T>(_ make: @escaping (Int) -> T) -> (UnsafeRawPointer) -> Void {
    { raw in
      for (k, (fails, yields)) in plan.enumerated() {
        let object = Object(k)
        _ = create(0x3119, none, raw, none, nil, nil) {
          for _ in 0..<yields { await Task.yield() }
          if fails { throw Stop(object: object) }
          return make(object.n)
        }
      }
    }
  }
  failures = []
  toFill = fill(makeInt)
  toSee = { let v = UnsafeMutablePointer(mutating: $0.assumingMemoryBound(to: Int?.self)).move(); if let v { ints.append(v) }; return v != nil }
  await groupInt()
  say("group int", n, ints.sorted(), failures.sorted())
  failures = []
  toFill = fill(makeString)
  toSee = { let v = UnsafeMutablePointer(mutating: $0.assumingMemoryBound(to: String?.self)).move(); if let v { strings.append(v) }; return v != nil }
  await groupString()
  say("group string", n, strings.sorted(), failures.sorted())
  toFill = { raw in
    for k in 0..<plan.count { let object = Object(k); _ = discard(0x7119, none, raw, none, nil, nil) { count(object.n - object.n) } }
  }
  do { try await discarding(Stop(object: Object(n))) ; say("discarding", n) } catch { say("discarding error", (error as! Stop).object.n) }
}

func manyWaits(_ n: Int) async {
  answers = (0..<(1 + random(20))).map { _ in true }
  failures = []
  var step = 0, sum = 0
  toSee = { sum += $0.load(as: Int.self); return false }
  toGive = { raw in
    let k = step, fails = k % 7 == 1, late = random(2) == 0
    step += k % 3 == 1 && fails ? 2 : 1
    let go = {
      if k % 3 != 1 { unsafeBitCast(raw, to: UnsafeContinuation<Int, Never>.self).resume(returning: k * n) }
      else if fails { unsafeBitCast(raw, to: UnsafeContinuation<Int, any Error>.self).resume(throwing: Stop(object: Object(k))) }
      else { unsafeBitCast(raw, to: UnsafeContinuation<Int, any Error>.self).resume(returning: k) }
    }
    if late { DispatchQueue.global().async(execute: go) } else { go() }
  }
  await waits()
  say("waits", n, step, sum, failures)
}

func allWaits(_ n: Int) async {
  await groups(n)
  await manyWaits(n)
  await waiting("int", makeInt, showInt, n, value_Int, valueThrowing_Int, [oneLet_Int, lets_Int], [oneLetThrowing_Int, letsThrowing_Int], wait_Int, waitThrowing_Int)
  await waiting("string", makeString, showString, n, value_String, valueThrowing_String, [oneLet_String, lets_String], [oneLetThrowing_String, letsThrowing_String], wait_String, waitThrowing_String)
  await waiting("big", makeBig, showBig, n, value_Big, valueThrowing_Big, [oneLet_Big, lets_Big], [oneLetThrowing_Big, letsThrowing_Big], wait_Big, waitThrowing_Big)
  await waiting("object", { Object($0) }, showObject, n, value_Object, valueThrowing_Object, [oneLet_Object, lets_Object], [oneLetThrowing_Object, letsThrowing_Object], wait_Object, waitThrowing_Object)
  await waiting("frail", makeFrail, showFrail, n, value_Frail, valueThrowing_Frail, [oneLet_Frail, lets_Frail], [oneLetThrowing_Frail, letsThrowing_Frail], wait_Frail, waitThrowing_Frail)
  await waiting("big?", makeBig, showBig, n, value, valueThrowing, [oneLet, lets], [oneLetThrowing, letsThrowing], wait, waitThrowing)
  await waiting("int?", makeInt, showInt, n, value, valueThrowing, [oneLet, lets], [oneLetThrowing, letsThrowing], wait, waitThrowing)
  await waiting("frail?", makeFrail, showFrail, n, value, valueThrowing, [oneLet, lets], [oneLetThrowing, letsThrowing], wait, waitThrowing)
}
