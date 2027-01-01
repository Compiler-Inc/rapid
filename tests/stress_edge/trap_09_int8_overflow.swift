@inline(never) func id<T>(_ x: T) -> T { x }
let x = id(Int8(127)) + id(Int8(1))
print("SHOULD_TRAP:\(x)")
