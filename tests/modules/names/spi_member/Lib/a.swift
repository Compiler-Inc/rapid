public struct P { public init() {}; public func f(_ a: Any) -> String { "public" }; @_spi(T) public func f(_ a: Int) -> String { "spi" } }
