public protocol Measurement {
    associatedtype Unit: Equatable = Int
    static var scale: Int { get }
    var count: Int { get }
    func equal(_ a: Unit, _ b: Unit) -> Bool
}

extension Measurement {
    public static var scale: Int { 3 }
    public func equal(_ a: Unit, _ b: Unit) -> Bool { a == b }
}

public func scaled<T: Measurement>(_ value: T) -> Int {
    T.scale * value.count
}
