
// module: Swift
// Functions without a symbol, as the interface of the library declares them. test_library puts this behind prelude.swift.
extension Array {
  @_alwaysEmitIntoClient internal mutating func _endMutation()
}
@_alwaysEmitIntoClient public func _chain<T>(_ x: __owned T) -> T
@_alwaysEmitIntoClient public func _ping()
@_alwaysEmitIntoClient public func _pong()
@_alwaysEmitIntoClient public func _missing()
@_alwaysEmitIntoClient public func _callsMissing()
@inlinable public func _hasSymbol()
@frozen public struct _Pair<T> {
  public var a: T
  public init(a: T)
  @_alwaysEmitIntoClient public init(twice a: T)
  @_alwaysEmitIntoClient public var again: T { get }
}
