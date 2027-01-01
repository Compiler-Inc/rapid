typealias MaybeCount = Int?
typealias Maybe<T> = T?

struct Named: Codable {
    var count: MaybeCount
    var text: Maybe<String>
    var plain: Int
}

struct Empty: Codable, ExpressibleByNilLiteral {
    var mark = 7
    init(nilLiteral: ()) {}
}

struct Holder<T: Codable>: Codable {
    typealias Slot = T?
    typealias Whole = T
    var slot: Slot
    var whole: Whole
    var empty: Empty
}
