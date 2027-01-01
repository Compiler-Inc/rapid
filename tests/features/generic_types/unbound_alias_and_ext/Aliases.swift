struct Holder<T: Sendable>: Sendable {
    let value: T
}

typealias SameHolder<U: Sendable> = Holder<U>
typealias ChainedHolder = SameHolder
typealias ListAlias = Swift.Array

extension SameHolder {
    func copy() -> SameHolder { self }
}
