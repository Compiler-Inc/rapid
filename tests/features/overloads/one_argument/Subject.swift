struct S {
    func f(_ x: Int) -> String { "Int" }
    func f(_ x: Any) -> String { "Any" }
    func f(_ x: Double) -> String { "Double" }
    func g(_ x: Int, _ y: Int = 0) -> String { "Int default" }
    func g<T>(_ x: T) -> String { "T" }
    func h(_ x: Int?) -> String { "Int?" }
    func h<T>(_ x: T) -> String { "T" }
    func i(_ x: Double) -> String { "Double" }
    func i<T>(_ x: T) -> String { "T" }
    static func j(_ x: Any) -> String { "Any" }
    static func j<T: BinaryInteger>(_ x: T) -> String { "Integer" }
    @_disfavoredOverload func k(_ x: Int) -> String { "disfavored" }
    func k(_ x: Any) -> String { "Any" }
}
func run() {
    let s = S(), v = 1, d = 1.5
    print(s.f(v), s.f(1), s.f(d), s.f(1.5), s.f("x"), s.f(1 + 2))
    print(s.g(v), s.g(1), s.g("x"))
    print(s.h(v), s.h(1), s.h(nil), s.h("x"))
    print(s.i(v), s.i(1), s.i(1.5), s.i(-1))
    print(S.j(v), S.j(1), S.j("x"))
    print(s.k(v), s.k(1))
}
