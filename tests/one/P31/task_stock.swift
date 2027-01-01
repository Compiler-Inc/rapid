// The probes of task_probes.c in Swift. The generic ones also get the names of the concrete ones, by the linker.
import _Concurrency
import Builtin

public struct Exec { public var bits: Builtin.Executor? }
public struct Made { public var task: Builtin.NativeObject; public var context: Builtin.RawPointer }

@_silgen_name("t_create") public func create<T>(
  _ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec, _ owned: __owned (any TaskExecutor)?,
  _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> T
) -> Made {
  let r = Builtin.createTask(flags: flags, initialSerialExecutor: serial.bits, taskGroup: group?._rawValue,
    initialTaskExecutor: first.bits, initialTaskExecutorConsuming: owned, taskName: name?._rawValue, operation: op)
  return Made(task: r.0, context: r.1)
}
@_silgen_name("t_discard") public func discard(
  _ flags: Int, _ serial: Exec, _ group: UnsafeRawPointer?, _ first: Exec, _ owned: __owned (any TaskExecutor)?,
  _ name: UnsafePointer<UInt8>?, _ op: __owned @escaping () async throws -> Void
) -> Made {
  let r = Builtin.createDiscardingTask(flags: flags, initialSerialExecutor: serial.bits, taskGroup: group?._rawValue,
    initialTaskExecutor: first.bits, initialTaskExecutorConsuming: owned, taskName: name?._rawValue, operation: op)
  return Made(task: r.0, context: r.1)
}
@_silgen_name("t_resume") public func resume<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>) {
  Builtin.resumeNonThrowingContinuationReturning(c, v.move())
}
@_silgen_name("t_resume_throwing") public func resumeThrowing<T>(_ c: Builtin.RawUnsafeContinuation, _ v: UnsafeMutablePointer<T>) {
  Builtin.resumeThrowingContinuationReturning(c, v.move())
}
@_silgen_name("t_resume_error") public func resumeError(_ c: Builtin.RawUnsafeContinuation, _ e: __owned any Error) {
  Builtin.resumeThrowingContinuationThrowing(c, e)
}
@_silgen_name("t_inside") func inside()
@_silgen_name("t_local") public func local<T>(_ key: Builtin.RawPointer, _ v: UnsafeMutablePointer<T>) {
  let token = Builtin.addTaskLocalValue(key, v.move())
  inside()
  Builtin.removeTaskLocalValue(token)
}
@_silgen_name("t_cancel") public func cancel(_ f: () -> Void) {
  let r = Builtin.taskAddCancellationHandler(handler: f)
  inside()
  Builtin.taskRemoveCancellationHandler(record: r)
}
@_silgen_name("t_escalate") public func escalate(_ f: (UInt8, UInt8) -> Void) {
  let r = Builtin.taskAddPriorityEscalationHandler(handler: f)
  inside()
  Builtin.taskRemovePriorityEscalationHandler(record: r)
}
@_silgen_name("t_shield") public func shield() -> Bool {
  let pushed = Builtin.taskCancellationShieldPush()
  inside()
  Builtin.taskCancellationShieldPop()
  return Bool(pushed)
}
@_silgen_name("t_main") public func main() -> Exec { Exec(bits: Builtin.buildMainActorExecutorRef()) }
@_silgen_name("t_default") public func plain(_ a: AnyObject) -> Exec { Exec(bits: Builtin.buildDefaultActorExecutorRef(a)) }
@_silgen_name("t_ordinary") public func ordinary<E: SerialExecutor>(_ a: E) -> Exec {
  Exec(bits: Builtin.buildOrdinarySerialExecutorRef(a))
}
@_silgen_name("t_complex") public func complex<E: SerialExecutor>(_ a: E) -> Exec {
  Exec(bits: Builtin.buildComplexEqualitySerialExecutorRef(a))
}
@_silgen_name("t_task_executor") public func task<E: TaskExecutor>(_ a: E) -> Exec {
  Exec(bits: Builtin.buildOrdinaryTaskExecutorRef(a))
}

// What waits. `t_see` takes the value of a group and only looks at that of the others.
@_silgen_name("t_more") func more() -> Bool
@_silgen_name("t_see") func see(_ p: UnsafeRawPointer) -> Bool
@_silgen_name("t_failed") func failed(_ e: __owned any Error)
@_silgen_name("t_give") func give(_ c: UnsafeRawPointer)
@_silgen_name("t_fill") func fill(_ g: UnsafeRawPointer)
func show<T>(_ v: T) { withUnsafePointer(to: v) { _ = see($0) } }

@_silgen_name("w_value") public func value<T>(_ t: Task<T, Never>) async -> T { await t.value }
@_silgen_name("w_value_throwing") public func valueThrowing<T>(_ t: Task<T, any Error>) async throws -> T { try await t.value }

func collect<T>(_: T.Type) async {
  let next = UnsafeMutablePointer<T?>.allocate(capacity: 1)
  defer { next.deallocate() }
  try! await withThrowingTaskGroup(of: T.self) { g in
    fill(unsafeBitCast(g, to: UnsafeRawPointer.self))
    while true {
      do { next.initialize(to: try await g.next()) } catch { failed(error); continue }
      if !see(next) { break }
    }
  }
}
@_silgen_name("w_group_Int") public func groupInt() async { await collect(Int.self) }
@_silgen_name("w_group_String") public func groupString() async { await collect(String.self) }
@_silgen_name("w_discarding") public func discarding(_ e: any Error) async throws {
  try await withThrowingDiscardingTaskGroup { g in fill(unsafeBitCast(g, to: UnsafeRawPointer.self)); throw e }
}

struct Sent<T>: @unchecked Sendable { let run: () async throws -> T }
@_silgen_name("w_let") public func oneLet<T>(_ op: @escaping () async throws -> T) async {
  let op = Sent(run: op)
  while more() {
    async let x = try! await op.run()
    while more() { show(await x) }
  }
}
@_silgen_name("w_let_throwing") public func oneLetThrowing<T>(_ op: @escaping () async throws -> T) async {
  let op = Sent(run: op)
  while more() {
    async let x = op.run()
    while more() { do { show(try await x) } catch { failed(error) } }
  }
}
@_silgen_name("w_lets") public func lets<T>(_ op: @escaping () async throws -> T) async {
  let op = Sent(run: op)
  while more() {
    async let x = try! await op.run()
    async let y = try! await op.run()
    async let z = try! await op.run()
    while more() { show(await x) }
    while more() { show(await y) }
    while more() { show(await z) }
  }
}
@_silgen_name("w_lets_throwing") public func letsThrowing<T>(_ op: @escaping () async throws -> T) async {
  let op = Sent(run: op)
  while more() {
    async let x = op.run()
    async let y = op.run()
    async let z = op.run()
    while more() { do { show(try await x) } catch { failed(error) } }
    while more() { do { show(try await y) } catch { failed(error) } }
    while more() { do { show(try await z) } catch { failed(error) } }
  }
}
@_silgen_name("w_wait") public func wait<T>() async -> T {
  await withUnsafeContinuation { give(unsafeBitCast($0, to: UnsafeRawPointer.self)) }
}
@_silgen_name("w_wait_throwing") public func waitThrowing<T>() async throws -> T {
  try await withUnsafeThrowingContinuation { give(unsafeBitCast($0, to: UnsafeRawPointer.self)) }
}
@_silgen_name("w_waits") public func waits() async {
  while more() {
    let a: Int = await wait()
    show(a)
    do { show(try await waitThrowing() as Int) } catch { failed(error); continue }
    let c: Int = await wait()
    show(c)
  }
}
