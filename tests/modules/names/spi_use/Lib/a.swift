@_spi(Tools) public func secret() -> Int { 4 }
@_spi(Tools) public struct S { public var a: Int; public init(a: Int) { self.a = a } }
public struct Pub { public init() {}; @_spi(Tools) public func hid() -> Int { 6 }; public func open() -> Int { 1 } }
