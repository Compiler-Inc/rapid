import Combine

struct Odd: Error {}
enum Note: MishapCarrier, Sendable {
    case mishap(Mishap)
    case beep
}
@MainActor final class Counter: Screen<Int, String, Note> {
    override func handle(_ action: String) {
        state.value += action.count
        if action == "bad" { run { throw Odd() } }
        if action == "stop" { run { throw CancellationError() } }
        if action == "own" { run({ throw Odd() }, orFail: { print("own", $0) }) }
    }
}
@MainActor final class Silent: Screen<Int, String, Int> {}
@MainActor final class Face {
    func show(_ n: Int) { print("show", n) }
}
let counter = Counter(state: 0)
let face = Face()
let a = counter.bind(Face.show, of: face)
let b = counter.events.sink { print($0) }
counter.handle("one")
counter.handle("bad")
counter.handle("stop")
counter.handle("own")
await counter.perform("four", until: { $0 > 10 })
for _ in 0..<20 { await Task.yield() }
Silent(state: 1).didFail(Odd())
