// A protocol whose associated type has to be one of itself: `Field == Self` with `Field: Algebra` must not make Algebra a
// protocol that inherits from itself.
public protocol Space {
    associatedtype Field: Algebra
    func scaled(by factor: Field) -> Self
}

public protocol Algebra: Space where Field == Self {
    associatedtype Part: Ordered
    static var zero: Self { get }
    var parts: [Part] { get }
}

public protocol Ordered: Algebra where Part == Self {
    var size: Int { get }
}

public struct Whole: Ordered {
    public var size: Int
    public init(_ size: Int) { self.size = size }
    public static var zero: Whole { Whole(0) }
    public var parts: [Whole] { [self] }
    public func scaled(by factor: Whole) -> Whole { Whole(size * factor.size) }
}

public struct Pair: Algebra {
    public var a: Whole, b: Whole
    public init(_ a: Int, _ b: Int) { self.a = Whole(a); self.b = Whole(b) }
    public static var zero: Pair { Pair(0, 0) }
    public var parts: [Whole] { [a, b] }
    public func scaled(by factor: Pair) -> Pair { Pair(a.size * factor.a.size - b.size * factor.b.size, a.size * factor.b.size + b.size * factor.a.size) }
}
