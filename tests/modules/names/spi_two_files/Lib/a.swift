public func pick(_ a: Any) -> String { "public" }
@_spi(Tools) public func pick(_ a: Int) -> String { "spi" }
@_spi(Tools) public struct Hid { public init() {}; public func f() -> Int { 3 } }
