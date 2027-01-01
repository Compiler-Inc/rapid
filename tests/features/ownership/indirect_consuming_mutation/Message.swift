public struct Message: Sendable {
    public enum Kind: Sendable { case first, second }
    public var kind: Kind
    public var values: [Int]
}
