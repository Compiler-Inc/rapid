@inline(never) func id<T>(_ x: T) -> T { x }
let x = id(UInt(0)) - id(UInt(1))
print("SHOULD_TRAP:\(x)")
