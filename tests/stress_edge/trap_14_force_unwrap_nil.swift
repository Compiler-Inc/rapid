@inline(never) func id<T>(_ x: T) -> T { x }
let opt: Int? = id(nil)
print("SHOULD_TRAP:\(opt!)")
