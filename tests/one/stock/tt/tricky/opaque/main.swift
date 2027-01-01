protocol P { var n: Int { get } }
struct A: P { var n = 1 }
struct B<T>: P { var t: T; var n: Int { 2 } }
func one() -> some P { A() }
func two() -> (some P, x: some Equatable) { (A(), x: 3) }
func gen<T>(_ t: T) -> some P { B(t: t) }
func opt(_ f: Bool) -> (some P)? { f ? A() : nil }
func arr() -> [some P] { [A(), A()] }
func nest() -> some P { gen(one()) }
func early(_ f: Bool) -> some P { if f { return B(t: 1) }; return B(t: 2) }
struct S { var p: some P { A() }; let q: some P = A(); subscript(i: Int) -> some P { B(t: i) }; static var s: some P { A() } }
extension S { func e() -> some P { B(t: self) } }
extension Array { func wrapped() -> some P { B(t: self) } }
class C { func m() -> some Sequence<Int> { [1, 2] } }
print(one().n, two().x, gen(1).n, opt(true)?.n ?? 0, arr().count, nest().n, early(true).n, S().p.n, S().q.n, S()[1].n, S.s.n, S().e().n, [1].wrapped().n, Array(C().m()))
