public struct Box<T: Equatable>: Equatable {
    public var v: T, n: Int
    public init(_ v: T, _ n: Int) { self.v = v; self.n = n }
    public static func == (a: Box<T>, b: Box<T>) -> Bool { a.v == b.v }
}
