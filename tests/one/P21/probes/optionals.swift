class C { var n = 1; var next: C?; func go() -> Int { 1 }; func opt() -> C? { nil }; func ret() -> C { self } }
class D: C {}
struct S { var a: C?; var n: Int; mutating func up() {}; func get() -> C? { a } }
protocol P { func p() }
extension C: P { func p() {} }
func mayThrow() throws -> C { C() }
func mayThrowOpt() throws -> C? { C() }
func w_wrap(_ c: C) -> C? { c }
func w_wrap2(_ c: C) -> C?? { c }
func w_generic<T>(_ c: T) -> T? { c }
func w_map(_ c: D?) -> C? { c }
func w_map_exist(_ c: C?) -> (any P)? { c }
func f_force(_ c: C?) -> C { c! }
func f_force_int(_ c: Int?) -> Int { c! }
func f_force_generic<T>(_ c: T?) -> T { c! }
func f_force_place(_ s: inout S) { s.a!.n = 4 }
func f_iuo(_ c: C!) -> C { c }
func c_chain(_ c: C?) -> Int? { c?.n }
func c_method(_ c: C?) -> Int? { c?.go() }
func c_two(_ c: C?) -> Int? { c?.next?.n }
func c_opt(_ c: C?) -> C? { c?.opt() }
func c_generic<T: P>(_ c: T?) -> ()? { c?.p() }
func c_place(_ s: inout S?) { s?.up() }
func c_assign(_ s: inout S?) { s?.n = 3 }
func c_ignore(_ c: C?) { c?.go() }
func t_try() -> C? { try? mayThrow() }
func t_try_opt() -> C? { try? mayThrowOpt() }
func t_force() -> C { try! mayThrow() }
func t_generic<T>(_ f: () throws -> T) -> T? { try? f() }
func q_ternary(_ b: Bool, _ c: C) -> C? { b ? c : nil }
