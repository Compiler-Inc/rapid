@inline(never) func id<T>(_ x: T) -> T { x }
let x = -id(Int.min)
print("SHOULD_TRAP:\(x)")
