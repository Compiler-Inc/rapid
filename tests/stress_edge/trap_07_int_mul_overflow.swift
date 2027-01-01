@inline(never) func id<T>(_ x: T) -> T { x }
let x = id(Int.max) * id(2)
print("SHOULD_TRAP:\(x)")
