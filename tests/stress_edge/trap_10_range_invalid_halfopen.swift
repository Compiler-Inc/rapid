@inline(never) func id<T>(_ x: T) -> T { x }
let r = id(10)..<id(5)
print("SHOULD_TRAP:\(r.count)")
