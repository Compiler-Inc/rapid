// Conformances that this module states for types and protocols of the library: names that use them have to say which.
public struct Need<T: Comparable> { public var x: Int = 0; public init() {} }
public struct Text<T: CustomStringConvertible> { public init() {} }
public struct Many<each T: CustomStringConvertible> { public init() {} }
public class Plain { public init() {} }
public class Sub: Plain {}
public struct Own: Hashable { public var x: Int = 0; public init() {}; public static func == (a: Own, b: Own) -> Bool { true }; public func hash(into h: inout Hasher) {} }
public struct Box<T> { public init() {} }
public struct Two<T, U> { public init() {} }
public struct Move<T: ~Copyable>: ~Copyable { public init() {} }
extension Move: Copyable where T: Copyable {}
extension Own: Comparable { public static func < (a: Own, b: Own) -> Bool { false } }
extension Optional: @retroactive Comparable where Wrapped: Comparable { public static func < (a: Wrapped?, b: Wrapped?) -> Bool { false } }
extension Array: @retroactive Comparable where Element: Comparable { public static func < (a: [Element], b: [Element]) -> Bool { false } }
extension Result: @retroactive CustomStringConvertible where Success: CustomStringConvertible { public var description: String { "" } }
extension Optional: @retroactive CustomStringConvertible where Wrapped: AnyObject { public var description: String { "" } }
extension Set: @retroactive Comparable where Element: Comparable { public static func < (a: Set<Element>, b: Set<Element>) -> Bool { false } }

public func one(_ a: Need<Int?>, _ b: Need<[Int]>, _ c: Need<Own>) {}
public func deep(_ a: Need<Int??>, _ b: Need<[Int?]>, _ c: Need<[[Int]?]>, _ d: Need<Set<Own>?>) {}
public func inClass(_ a: Text<Plain?>, _ b: Text<Sub?>, _ c: Text<Result<Int, Never>>) {}
public func open<T: Comparable>(_ t: T, _ a: Need<T?>, _ b: Need<[T]>, _ c: Need<T>) {}
public func open2<T, U: Comparable, V: Comparable>(_ t: T, _ a: Need<U?>, _ b: Need<[V?]>) {}
public func result() -> Need<Int?> { Need() }
public func nested(_ a: Box<Need<Int?>>, _ b: Two<Need<Int?>, Need<[Int]>>) -> (Need<Int?>) -> Need<Int?> { { $0 } }
extension Need where T == Int? { public func same() {} }
extension Need { public func own(_ a: Need<T?>) {} }
public var stored: Need<Int?> = Need()
extension AnyKeyPath: @retroactive CustomStringConvertible { public var description: String { "" } }
public func inherited(_ a: Text<AnyKeyPath>, _ b: Text<KeyPath<Own, Int>>, _ c: Text<Result<KeyPath<Own, Int>, Never>>) {}
public func packs(_ a: Many<Plain?, Int, KeyPath<Own, Int>>, _ b: Many<Plain?>, _ c: Many<Int>, _ d: Many< >) {}
public func packs<each T: CustomStringConvertible>(_ t: repeat each T, a: Many<repeat each T>, b: Many<repeat Result<each T, Never>>) {}
extension Set: Mark { public func mark() {} }
extension Dictionary: Mark { public func mark() {} }
extension Dictionary: Marks where Value: Mark { public typealias A = Int }
public protocol Mark { func mark() }
public protocol Marks { associatedtype A }
public class Table<T: Hashable, U: Collection> where U.Element: Mark { public init() {}; public func own() {}; public struct In<V: Mark> {} }
extension Table: Marks { public typealias A = T }
extension Table.In: Mark where V: Hashable { public func mark() {} }
public func marks(_ a: Set<Int>, _ b: [Set<String>: Int]) -> any Mark { a }
