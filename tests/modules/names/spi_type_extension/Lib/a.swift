@_spi(A) public struct S { public init() {} }
@_spi(A) extension S { public func f(_ a: Any) -> String { "A" } }
extension S { @_spi(B) public func f(_ a: Int) -> String { "B" } }
