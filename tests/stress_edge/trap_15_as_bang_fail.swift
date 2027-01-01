class A { var x = 1 }
class B: A { var y = 2 }
@inline(never) func id<T>(_ x: T) -> T { x }
let a: A = id(A())
let b = a as! B
print("SHOULD_TRAP:\(b.y)")
