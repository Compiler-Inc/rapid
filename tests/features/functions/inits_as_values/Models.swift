struct Point: Equatable {
    var x: Int
    var name: String
    init(_ x: Int) { self.x = x; name = "p\(x)" }
}

enum Item { case text(String), pair(Int, Int), none }

struct Box<T> {
    var value: T
    init(_ value: T) { self.value = value }
}

struct Failure: Error { var code: Int }

struct Checked {
    var n: Int
    init(_ n: Int) throws {
        if n < 0 { throw Failure(code: n) }
        self.n = n
    }
}

final class Node {
    let name: String
    init(_ name: String) { self.name = name }
}
