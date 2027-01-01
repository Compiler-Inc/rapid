struct Wrap<Value: Codable>: Codable {
    var value: Value
    static func make(_ v: Value) -> Wrap<Value> { Wrap(value: v) }
    func keep() -> Bool { true }
}

extension Wrap {
    init<Wrapped>(items: [Wrapped]) where Value == Wrapped? {
        let first: Value = items.first
        let copy = Self.make(first)
        self.init(value: copy.value)
    }
}

func checkWrap<T>(_ w: Wrap<T?>) -> Bool {
    w.keep()
}
