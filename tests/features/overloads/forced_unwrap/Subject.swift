struct S {
    var s: String
    init!(a: Int) { s = "iuo init" }
    init(a: Double) { s = "double init" }
}
func f(_ x: Int) -> Int! { x }
func f(_ x: Any) -> String { "any" }
func g() -> Int! { 1 }
func g() -> String { "text" }
func h(_ x: Int?) -> String { "Int?" }
func h(_ x: Int) -> String { "Int" }
func run() {
    let s = S(a: 1)
    print(s as Any)
    print(S(a: 1).s)
    let t: S = S(a: 1)
    print(t.s)
    let v: Int! = 2
    print(h(v), h(g()))
    let i: Int = g()
    print(i)
}
