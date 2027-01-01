public struct Odd {
    public var `self` = 3
    public init() {}
    public func read() -> Int { self.`self` }
    public mutating func grow() { self.`self` += 1 }
    public static var path: WritableKeyPath<Odd, Int> { \Odd.`self` }
}

public enum Way: String {
    case `self`, `init`, other
    public static func first() -> Way { .`self` }
    public static func second() -> Way { Way.`self` }
    public static func third() -> Way { Way.`init` }
}
