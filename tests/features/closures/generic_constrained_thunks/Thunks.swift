public func applySet<T: Hashable>(_ items: [T], _ f: @escaping (Set<T>) -> Int) -> Int {
    func apply<U>(_ u: U, _ body: (U) -> Int) -> Int { body(u) }
    return apply(Set(items), f)
}

public func applyDict<K: Hashable, V>(_ dict: [K: V], _ f: @escaping ([K: V]) -> Int) -> Int {
    func apply<U>(_ u: U, _ body: (U) -> Int) -> Int { body(u) }
    return apply(dict, f)
}

public func makeSingletonSet<T: Hashable>(_ x: T) -> Set<T> {
    let mk: (T) -> Set<T> = { Set([$0]) }
    func apply<U, R>(_ u: U, _ body: (U) -> R) -> R { body(u) }
    return apply(x, mk)
}

public func countAssocSet<S: Sequence>(_ s: S) -> Int where S.Element: Hashable {
    let fn: (Set<S.Element>) -> Int = { $0.count }
    func apply<U>(_ u: U, _ body: (U) -> Int) -> Int { body(u) }
    return apply(Set(s), fn)
}

public func lookupAssocDict<S: Sequence, V>(_ s: S, _ value: V, _ key: S.Element) -> V? where S.Element: Hashable {
    let fn: ([S.Element: V]) -> V? = { $0[key] }
    func apply<U, R>(_ u: U, _ body: (U) -> R) -> R { body(u) }
    var dict: [S.Element: V] = [:]
    for item in s { dict[item] = value }
    return apply(dict, fn)
}

public func closedRangeCheck<T: Comparable>(_ r: ClosedRange<T>, _ f: @escaping (ClosedRange<T>) -> Bool) -> Bool {
    func apply<U, R>(_ u: U, _ body: (U) -> R) -> R { body(u) }
    return apply(r, f)
}

public func tupleBoxScore<T: Hashable & Sendable>(_ x: T, _ weight: Int) -> Int {
    let fn: ((Box<T>, Int)) -> Int = { $0.1 * 2 }
    func apply<U>(_ u: U, _ body: (U) -> Int) -> Int { body(u) }
    return apply((Box(x), weight), fn)
}

public func splatBoxScore<T: Hashable & Sendable>(_ x: T, _ weight: Int) -> Int {
    let fn: (Box<T>, Int) -> Int = { _, n in n + 3 }
    func apply<A, B>(_ a: A, _ b: B, _ body: ((A, B)) -> Int) -> Int { body((a, b)) }
    return apply(Box(x), weight, fn)
}

public func escapingBox<T: Hashable & Sendable>(_ x: T, _ f: (Box<T>) -> Int) -> Int {
    return withoutActuallyEscaping(f) { esc in
        let list: [(Box<T>) -> Int] = [esc]
        return list[0](Box(x))
    }
}

public func typedThrowSet<T: Hashable & Sendable>(_ x: T, _ mk: @escaping (Set<T>) throws(TaggedError<T>) -> Set<T>) -> Int {
    func apply<U, R, E: Error>(_ u: U, _ body: (U) throws(E) -> R) throws(E) -> R { try body(u) }
    do {
        return try apply(Set([x]), mk).count
    } catch {
        switch error {
        case let .rejected(s): return -s.count
        }
    }
}

public func consumingSetCount<T: Hashable>(_ x: T) -> Int {
    let fn: (consuming Set<T>) -> Int = { $0.count }
    func apply<U>(_ u: consuming U, _ body: (consuming U) -> Int) -> Int { body(u) }
    return apply(Set([x]), fn)
}

public func borrowingSetCount<T: Hashable>(_ x: T) -> Int {
    let fn: (borrowing Set<T>) -> Int = { $0.count }
    func apply<U>(_ u: borrowing U, _ body: (borrowing U) -> Int) -> Int { body(u) }
    return apply(Set([x]), fn)
}

public func methodRefSet<T: Hashable>(_ handler: SetHandler<T>, _ s: Set<T>) -> Int {
    func apply<U>(_ u: U, _ body: (U) -> Int) -> Int { body(u) }
    return apply(s, handler.count)
}

@MainActor
public func mainActorBox<T: Hashable & Sendable>(_ x: T, _ f: @escaping @MainActor @Sendable (Box<T>) -> Int) async -> Int {
    let h: @Sendable (Box<T>) async -> Int = f
    return await h(Box(x))
}

public func isolatedAnyBox<T: Hashable & Sendable>(_ x: T, _ f: @escaping @isolated(any) @Sendable (Box<T>) -> Int) async -> Int {
    let h: @Sendable (Box<T>) async -> Int = f
    return await h(Box(x))
}
