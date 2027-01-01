// fuzz: written
public protocol Space { associatedtype Field: Algebra }
public protocol Algebra: Space where Field == Self {
    associatedtype Part: Ordered
    static var zero: Self { get }
}
public protocol Ordered: Algebra where Part == Self {}
public func test<F: Algebra>(_ f: F) { _ = F.Part.zero }
