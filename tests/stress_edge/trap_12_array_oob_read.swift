@inline(never) func id<T>(_ x: T) -> T { x }
let arr = id([1, 2, 3])
let x = arr[id(arr.count)]
print("SHOULD_TRAP:\(x)")
