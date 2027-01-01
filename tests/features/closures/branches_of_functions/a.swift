nonisolated(unsafe) var log: [String] = []
@MainActor final class Model { var n = 0; func back() { n += 1; log.append("back \(n)") } ; func add(_ x: Int) -> Int { x + n } }
struct Acts { let close: () -> Void; let main: @MainActor () -> Void; var send: @Sendable () -> Void }
@MainActor func run(_ f: @escaping () -> Void) { f() }
@MainActor func runMain(_ f: @escaping @MainActor () -> Void) { f() }
@MainActor func runOpt(_ f: (@MainActor () -> Void)?) { f?() }
@MainActor func map(_ f: (Int) -> Any) { log.append("\(f(3))") }
@MainActor struct Page { let model: Model, acts: Acts
  func body(_ c: Bool) {
    runMain(c ? model.back : acts.main); run(c ? acts.send : acts.close); runMain(c ? acts.send : model.back)
    let f: @MainActor () -> Void = c ? model.back : acts.send; f()
    runOpt(c ? model.back : nil)
  } }
