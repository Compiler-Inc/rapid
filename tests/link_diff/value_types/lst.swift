public struct Lst {
    public let map: Pair
    public let flags: [String]
    public let items: [Pair]
    public init(map: Pair, flags: [String], items: [Pair]) { self.map = map; self.flags = flags; self.items = items }
}
