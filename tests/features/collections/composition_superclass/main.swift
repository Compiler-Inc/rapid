protocol P {}
class Parent { var value = 0 }
class A: Parent {}
class B: Parent, P {}
class C: Parent {}
let a = A()
let b: Parent & P = B()
let c = C()
[a, b, c].forEach { $0.value += 1 }
print(a.value, b.value, c.value)
