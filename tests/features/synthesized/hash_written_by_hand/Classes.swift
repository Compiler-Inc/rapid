open class Base: Hashable {
    public init() {}
    public static func == (lhs: Base, rhs: Base) -> Bool { lhs === rhs }
    open func hash(into hasher: inout Hasher) { hasher.combine(1) }
}
public class Sub: Base {
    public override func hash(into hasher: inout Hasher) { hasher.combine(2) }
}

public class Old { public var n = 1; public init() {} }
extension Old: Hashable {
    public static func == (lhs: Old, rhs: Old) -> Bool { lhs.n == rhs.n }
    public func hash(into hasher: inout Hasher) { hasher.combine(n) }
}

public actor Counter: Hashable {
    public init() {}
    public static func == (lhs: Counter, rhs: Counter) -> Bool { lhs === rhs }
    nonisolated public func hash(into hasher: inout Hasher) { hasher.combine(ObjectIdentifier(self)) }
}

@MainActor public class Screen: Hashable {
    var title = "a"
    nonisolated public init() {}
    nonisolated public static func == (lhs: Screen, rhs: Screen) -> Bool { lhs === rhs }
    nonisolated public func hash(into hasher: inout Hasher) { hasher.combine(ObjectIdentifier(self)) }
}

public class Cell<T> {
    let value: T
    public init(_ value: T) { self.value = value }
}
extension Cell: Equatable where T: Equatable {
    public static func == (lhs: Cell, rhs: Cell) -> Bool { lhs.value == rhs.value }
}
extension Cell: Hashable where T: Hashable {
    public func hash(into hasher: inout Hasher) { hasher.combine(value) }
}
