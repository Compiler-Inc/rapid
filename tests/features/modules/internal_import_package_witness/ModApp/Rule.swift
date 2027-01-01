import ModBase
public import ModMid

public struct ItemRule: MidRule {
    public let value: Int
    public init(_ value: Int) { self.value = value }
    package func matches(_ other: ItemRule) -> Bool { self.value == other.value }
}
