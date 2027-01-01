public struct Seed {
    public let x: Int
    public init(x: Int) { self.x = x }
}
public protocol Decode<Input> {
    associatedtype Input
    init(source: Input)
}
public protocol Reader {
    associatedtype Item
}
public protocol Store where Value: Decode<Seed> {
    associatedtype Contents: Reader
    typealias Value = Contents.Item
    var count: Int { get }
}
extension Store {
    public var count: Int { 42 }
}
