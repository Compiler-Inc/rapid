struct Weight {
    var grams: Int

    static let empty = Weight(grams: 0)
    static let blank = Weight(grams: 1)
    static func make() -> Weight { return Weight(grams: 1) }
}

extension Optional where Wrapped == Weight {
    static var blank: Weight? { return Weight(grams: 9) }
    static func make() -> Weight? { return nil }
    static var heavy: Weight? { return Weight(grams: 99) }
}

extension Optional {
    static var missing: Wrapped? { return nil }
}
