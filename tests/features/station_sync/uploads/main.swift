import Foundation

func show(_ step: Run.Step) -> String {
    switch step {
    case .sent: "sent"
    case .skipped: "skipped"
    case .stop(let outcome): "stop \(outcome)"
    }
}

for largest in [5, 2] {
    let server = Server(largest: largest)
    let run = Run(library: Shelf(), uploader: server, now: .now)
    var drained: Set<String> = []
    print(await run.all(["a", "", "none", "b"], drained: &drained) == nil, drained.sorted())
    print(await server.seen.sorted())
    print(await run.all(["locked", "a"], drained: &drained) == .stopped)
    print(show(await run.one("z", drained: &drained)))
    print(show(await run.halves([1, 2, 3])), show(await run.halves([1, 2, 13])))
}
await Shelf().watch(["x", "y"]) { number in print("call", number) }
