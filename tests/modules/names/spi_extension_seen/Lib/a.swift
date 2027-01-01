public struct P { public init() {}; public func f(_ a: Any) -> String { "public" } }
@_spi(T) extension P { public func f(_ a: Int) -> String { "spi" }; public var hid: Int { 1 } }
