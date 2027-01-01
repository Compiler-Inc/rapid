class Shape {
    class var corners: Int { 1 }
    func run(_ body: @escaping () -> Int) -> Int { body() }
    func direct() -> Int { run { Self.corners } }
    func nested() -> Int { run { self.run { Self.corners } + Self.corners } }
    static func runStatic(_ body: @escaping () -> Int) -> Int { body() }
    static func fromStatic() -> Int { runStatic { Self.corners } }
}

final class Square: Shape {
    override class var corners: Int { 20 }
}

struct Point {
    static let size = 5
    func run(_ body: @escaping () -> Int) -> Int { body() }
    func direct() -> Int { run { Self.size } }
    static func fromStatic() -> Int {
        let read = { Self.size }
        return read()
    }
}

