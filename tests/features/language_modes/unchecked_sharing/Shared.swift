import Foundation

final class Notes {
    var lines: [String] = []
    func add(_ line: String) { lines.append(line) }
}

nonisolated(unsafe) var openCount = 0

struct Registry {
    nonisolated(unsafe) static var names = ["first"]
    static let limit = 3
}

func remember(_ name: String) -> Int {
    Registry.names.append(name)
    openCount += 1
    return Registry.names.count + openCount
}

func collect() async -> [String] {
    let notes = Notes()
    notes.add("a")
    let task = Task { () -> Int in 4 }
    notes.add("\(await task.value)")
    return notes.lines
}
