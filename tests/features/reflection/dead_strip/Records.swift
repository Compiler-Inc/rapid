// Nothing in the program refers to these types and conformances by name: only the lists that the runtime reads lead to
// them. They have to stay when the linker takes out what is not used.
protocol Greets { func hi() -> String }
protocol Named { associatedtype Name; var name: Name { get } }

struct Lonely: Greets {
    var count = 1
    let title = "one"
    func hi() -> String { "hi \(count)" }
}

private struct Hidden { var depth = 2 }

enum Shape: Greets {
    case dot, circle(radius: Int), box(Int, Int)
    func hi() -> String { "shape" }
}

final class Keeper: Named {
    var name = "keeper"
    var kept: [Int] = [1, 2]
}

struct Wrapped<T> { var inner: T }
extension Wrapped: Greets where T: Greets { func hi() -> String { "wrapped " + inner.hi() } }

func values() -> [Any] {
    [Lonely(), Hidden(), Shape.circle(radius: 3), Keeper(), Wrapped(inner: Lonely()), Wrapped(inner: 4)]
}
