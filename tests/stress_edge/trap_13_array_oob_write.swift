@inline(never) func id<T>(_ x: T) -> T { x }
var arr = id([1, 2, 3])
arr[id(arr.count)] = 99
print("SHOULD_TRAP:\(arr[0])")
