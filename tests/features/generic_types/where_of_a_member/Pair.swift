struct W<T, E: Error> { var v: T; var e: E? }
extension W {
    func plain() -> String { "\(v)" }
    func a() -> String where E == Never { plain() + "n" }
    func b() -> String where T == Int { plain() + "\(v + 1)" }
    func c() -> String where T == () { plain() }
    func d() -> T where E == Never { let s = self; return s.v }
    func e(_ x: T) -> Self where T == Int { var s = self; s.v = x + v; return s }
}
extension W where E == Never { func f() -> String { a() + plain() } }
extension W where T == String { mutating func g() { v += "g"; v.append(plain()) } }
