import Foundation

public struct Empty {}

public class Box<T> {
    public var cb: (T) -> Void
    public var make: () -> T
    public var x: Int = 7
    public init(_ cb: @escaping (T) -> Void, _ make: @escaping () -> T) {
        self.cb = cb
        self.make = make
    }
}

public struct Outer<T> {
    public class Inner {
        public var cb: (T) -> Void
        public var x: Int = 3
        public init(_ cb: @escaping (T) -> Void) { self.cb = cb }
    }
}

public class PrivOpen<T> {
    private var t: T
    public var x: Int = 11
    public var e: Empty = Empty()
    public init(_ t: T) { self.t = t }
    public func read() -> T { t }
}

public class PrivFixed<T> {
    private var cb: (T) -> Void
    public var x: Int = 13
    public init(_ cb: @escaping (T) -> Void) { self.cb = cb }
    public func send(_ v: T) { cb(v) }
}

public class BaseG<U> {
    public var cb: (U) -> Void
    public var u: U
    public init(_ cb: @escaping (U) -> Void, _ u: U) {
        self.cb = cb
        self.u = u
    }
}

public class SubFixed<T>: BaseG<Int> {
    public var y: Int = 17
    public init() { super.init({ _ in }, 5) }
}

public class SubOpen<T>: BaseG<T> {
    public var y: Int = 19
    public var e: Empty = Empty()
    public init(_ t: T) { super.init({ _ in }, t) }
}

public class RefItem {
    public var tag: Int
    public init(_ tag: Int) { self.tag = tag }
}

public class WeakHolder<T: AnyObject> {
    public weak var item: T?
    public var x: Int = 23
    public init(_ item: T?) { self.item = item }
}

public class ObjGeneric<T>: NSObject {
    public var x: Int = 29
    public var t: T
    public var e: Empty = Empty()
    public init(_ t: T) { self.t = t }
}

public class ObjFixed<T>: NSObject {
    public var x: Int = 31
    public var cb: (T) -> Void
    public init(_ cb: @escaping (T) -> Void) { self.cb = cb }
}
