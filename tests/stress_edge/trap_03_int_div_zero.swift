@inline(never) func id<T>(_ x: T) -> T { x }
let x = id(42) / id(0)
print("SHOULD_TRAP:\(x)")
