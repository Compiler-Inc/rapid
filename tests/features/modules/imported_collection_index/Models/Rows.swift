public struct Rows<Key: Hashable, Value> {
    public subscript(key: Key) -> Value? { nil }
}
extension Rows: Collection {
    public var startIndex: Int { 0 }
    public var endIndex: Int { 0 }
    public func index(after i: Int) -> Int { i + 1 }
    public subscript(position: Int) -> (key: Key, value: Value) { fatalError() }
}
extension Rows: Equatable where Value: Equatable {
    public static func ==(lhs: Self, rhs: Self) -> Bool { true }
}
public enum Types {
    public typealias Entries<Value> = Rows<String, Value>
}
