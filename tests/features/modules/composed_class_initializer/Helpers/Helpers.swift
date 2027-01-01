public protocol Tagged {}

public final class Holder<Value> {
    public let value: Value

    init(_ value: Value) {
        self.value = value
    }
}

public func make<T, H>(_ value: T, as type: H.Type) -> H where H: Holder<T> & Tagged {
    H(value)
}
