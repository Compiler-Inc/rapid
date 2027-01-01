// Which actor a member belongs to, where names alone would give another answer.
protocol Source {
    @MainActor func load(_: Int) -> Int
    func load(_: String) -> Int
}
protocol Refined: Source {}

typealias UI = MainActor
@MainActor func helper(_ n: Int) -> Int { n * 2 }

struct Table: Refined {
    func load(_ n: Int) -> Int { helper(n) }        // on the main actor, by a requirement of a protocol further up
    func load(_ s: String) -> Int { s.count }       // on none
}

class Base {
    @MainActor func show(_ n: Int) -> Int { n }
    func show(_ s: String) -> Int { s.count }
}
final class Sub: Base {
    override func show(_ n: Int) -> Int { super.show(n) + helper(1) }
    override func show(_ s: String) -> Int { super.show(s) + 1 }
}

@UI final class Screen {
    var n = 1
    func draw() -> Int { n + helper(n) }
}

@MainActor protocol Shown { func size() -> Int; var name: String { get } }
nonisolated struct Free: Shown { func size() -> Int { 3 }; var name: String { "free" } }
