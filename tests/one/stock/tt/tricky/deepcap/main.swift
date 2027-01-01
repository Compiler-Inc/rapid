func now<T>(_ f: () -> T) -> T { f() }
func later(_ f: @escaping () -> Int) -> Int { f() }
func f(_ p: inout Int, _ q: Int) -> Int {
    var a = 1, b = 2
    let k = 7
    p += 1
    now { p += 1; a += k + q }
    now { now { b += 1 }; _ = later { b } }
    func one() { a += 1 }
    func two() { one(); b += q }
    now { two(); b += 1 }
    defer { a = 0 }
    now { p += b }
    return later { a + b }
}
var x = 1
print(f(&x, 2))
