public protocol HolderHost {}

public extension HolderHost {
    typealias Slot = Holder
}

public struct BadTitle: Error {}

@propertyWrapper
public final class Holder<Value> {
    public var wrappedValue: Value

    public init(_ value: Value) {
        self.wrappedValue = value
    }

    public init(title: String) where Value == Int {
        self.wrappedValue = title.count
    }

    public init(strictTitle: String) throws where Value == Int {
        if strictTitle.isEmpty { throw BadTitle() }
        self.wrappedValue = strictTitle.count * 10
    }
}

public struct Entry: HolderHost {
    @Slot(title: "rapid") public var score: Int
    public init() {}
}

public class GenericBase<T> {
    public var value: T
    public init(_ value: T) { self.value = value }
    public init(doubled n: Int) where T == Int { self.value = n * 2 }
}

public func runConstrainedInitChecks() -> String {
    let e = Entry()
    let b = GenericBase<Int>(doubled: 21)
    let ok = (try? Holder<Int>(strictTitle: "abc").wrappedValue) ?? -1
    let bad = (try? Holder<Int>(strictTitle: "").wrappedValue) ?? -1
    return "\(e.score)|\(b.value)|\(ok)|\(bad)"
}
