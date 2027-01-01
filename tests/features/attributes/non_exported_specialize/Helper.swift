@inline(never)
@inlinable
@_specialize(where T == Int)
public func pickValue<T>(_ x: T) -> T { x }
