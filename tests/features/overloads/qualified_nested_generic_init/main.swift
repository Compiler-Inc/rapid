let a = Scope.Box<Scope.Alpha>(value: 10)
let b = a.toBeta()
let g = a.toGamma()
print("\(b.value) \(g.value)")
