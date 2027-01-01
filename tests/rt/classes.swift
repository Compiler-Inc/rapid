open class Root {
    public var count: Int
    public let name: String
    public weak var link: Root?
    public init(count: Int, name: String) { self.count = count; self.name = name }
    public convenience init() { self.init(count: 0, name: "") }
    open func first() -> Int { count }
    open func second(_ x: Int) -> Int { x }
    public final func direct() -> Int { 1 }
    open class func make() -> Int { 2 }
    public static func fixed() -> Int { 3 }
    open var twice: Int { count * 2 }
    open subscript(i: Int) -> Int { get { i } set { count = newValue } }
}
open class Middle: Root {
    public var extra: Double = 0
    open override func second(_ x: Int) -> Int { x + 1 }
    open func third() {}
}
public final class Leaf: Middle {
    public var flag = false
    public override func first() -> Int { 5 }
    public override func third() {}
    public func fourth() {}
}
public class Empty { public init() {} }
public class OnlyFields { public var a = 1; public final var b = 2; final let c = 3 }
public class Box<T> {
    public var value: T
    public init(_ value: T) { self.value = value }
    public func get() -> T { value }
}
public class Table<K: Hashable, V>: Box<K> {
    public var other: V
    public init(_ k: K, _ v: V) { other = v; super.init(k) }
    public func look() -> V { other }
}
public class IntBox: Box<Int> {
    public var more = 1
    public func again() {}
}
public actor Counter {
    public var n = 0
    public func up() { n += 1 }
}
public class FromObjC: NSObject {
    public var size = 1
    public func grow() { size += 1 }
}
open class Coder: JSONEncoder {
    public var depth = 0
    open func deeper() { depth += 1 }
}
public class SubCoder: Coder {
    public var width = 0
    public func wider() { width += 1 }
}
