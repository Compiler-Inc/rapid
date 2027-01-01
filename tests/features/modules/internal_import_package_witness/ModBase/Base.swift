public protocol BaseRule {
    func matches(_ other: Self) -> Bool
}

@_spi(Internal) public protocol Labelled {
    var shortLabel: String { get }
}
