public enum Choice<T> {
    case absent
    case first(T)
    case empty
    case pair(left: Int, right: Int)
}

public func score(_ choice: Choice<Int>) -> Int {
    switch choice {
    case .absent: return -1
    case .first(let n): return n
    case .empty: return 0
    case let .pair(a, b): return a + b
    }
}
public func selected() -> Choice<Int> { .first(13) }

public enum Flag { case off, on }
public enum Amount { case none, some(count: Int) }
@frozen public enum Fixed { case a, b }

public func read(_ flag: Flag, _ amount: Amount, _ fixed: Fixed) -> Int {
    guard case .on = flag, case let .some(count) = amount, case .b = fixed else { return -1 }
    return count
}

public enum Point {
    indirect case position(value: (x: Int, y: Int))
    case origin
}

public func sum(_ point: Point) -> Int {
    if case let .position(value: p) = point { return p.x + p.y }
    return 0
}
