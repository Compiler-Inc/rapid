public struct Wrap<T> {
    public var value: T
    public init(_ value: T) { self.value = value }
}

public enum Scope {
    public typealias Entry = (name: String?, info: Wrap<Int>?)
}

func makeEntries() -> [Scope.Entry] {
    var items: [Scope.Entry] = []
    items.append(Scope.Entry(name: "first", info: nil))
    items.append(Scope.Entry("second", Wrap(9)))
    let existing: (String?, Wrap<Int>?) = ("third", Wrap(4))
    items.append(Scope.Entry(existing))
    return items
}

func describeEntries() -> String {
    makeEntries().map { entry in
        let n = entry.name ?? "none"
        let v = entry.info.map { "\($0.value)" } ?? "nil"
        return "\(n):\(v)"
    }.joined(separator: ",")
}
