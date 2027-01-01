@_spi(Internal) public import ModBase
import ModHost

extension ForeignItem {
    package var shortLabel: String { "item-\(id)" }
}
@_spi(Internal) extension ForeignItem: ModBase.Labelled {}

public func describePair() -> String {
    let a = ItemRule(5)
    let b = ItemRule(5)
    let f = ForeignItem(9)
    return "\(a.matches(b)) \(f.shortLabel)"
}
