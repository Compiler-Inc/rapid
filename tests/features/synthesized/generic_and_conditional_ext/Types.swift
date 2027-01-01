public struct Box<T> {
    public let value: T
}
extension Box: Equatable where T: Equatable {}
extension Box: Hashable where T: Hashable {}
public func == <T: Equatable>(lhs: Box<T>, rhs: Box<T>) -> Bool {
    lhs.value == rhs.value
}

public struct SepHash<T> {
    public let value: T
}
extension SepHash: Equatable where T: Equatable {}
extension SepHash: Hashable where T: Hashable {}
extension SepHash where T: Hashable {
    public func hash(into hasher: inout Hasher) {
        hasher.combine(value)
    }
}

public struct SepEq<T> {
    public let value: T
}
extension SepEq: Equatable where T: Equatable {}
extension SepEq where T: Equatable {
    public static func == (lhs: SepEq<T>, rhs: SepEq<T>) -> Bool {
        lhs.value == rhs.value
    }
}

public struct Pair<A: Hashable, B: Hashable>: Hashable {
    public let first: A
    public let second: B
}
public func == <A: Equatable, B: Equatable>(lhs: Pair<A, B>, rhs: Pair<A, B>) -> Bool {
    lhs.first == rhs.first && lhs.second == rhs.second
}

public struct CondHash<T>: Hashable where T: Hashable {
    public let item: T
}
extension CondHash where T: Hashable {
    public func hash(into hasher: inout Hasher) {
        hasher.combine(item)
    }
}

public struct DiffArgs<T>: Equatable, Hashable {
    public let tag: Int
}
public func == <A, B>(lhs: DiffArgs<A>, rhs: DiffArgs<B>) -> Bool {
    lhs.tag == rhs.tag
}

public struct Outer<T: Hashable> {
    public struct Inner: Hashable {
        public let value: T
    }
}
public func == <T: Hashable>(lhs: Outer<T>.Inner, rhs: Outer<T>.Inner) -> Bool {
    lhs.value == rhs.value
}
