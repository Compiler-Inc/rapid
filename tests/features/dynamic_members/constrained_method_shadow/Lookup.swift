public struct BoxA { public var label: String }
public struct BoxB { public var score: Int }

@dynamicMemberLookup
public struct Ref<T> {
    public var inner: T
    public init(_ inner: T) { self.inner = inner }
    public subscript<R>(dynamicMember key: KeyPath<T, R>) -> R {
        inner[keyPath: key]
    }
}

public extension Ref where T == BoxA {
    func score(_ n: Int) -> Int { n * 2 }
}

public func readScore(_ r: Ref<BoxB>) -> Int {
    r.score
}

public func callScore(_ r: Ref<BoxA>) -> Int {
    r.score(5)
}
