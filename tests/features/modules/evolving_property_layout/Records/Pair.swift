public struct Pair {
    public var first: Int
    public private(set) var second: Int
    public var sum: Int { first + second }
    public var difference: Int {
        get { first - second }
        set { first = second + newValue }
    }
    public init(_ a: Int, _ b: Int) {
        first = a
        second = b
    }
}
