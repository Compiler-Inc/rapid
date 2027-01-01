// Only this file may set these. Everybody may read them.
nonisolated(unsafe) private(set) var updates = 0
nonisolated(unsafe) fileprivate(set) var names: [String] = ["first"]

struct Totals {
    nonisolated(unsafe) private(set) static var sum = 1
    nonisolated(unsafe) fileprivate(set) static var words: [String] = []
    private(set) var count = 2
    static func add(_ n: Int) { sum += n; words.append("\(n)") }
    mutating func more() { count += 1 }
}

final class Box {
    nonisolated(unsafe) private(set) static var made = 0
    private(set) var value = 10
    init() { Box.made += 1 }
    func raise() { value += 5 }
}

@MainActor private(set) var shown = 3
@MainActor func show() { shown += 1 }

func update(_ name: String) { updates += 1; names.append(name) }

struct Reader {
    static func sum() -> Int { Totals.sum * 1 }     // another type of the same file
}
