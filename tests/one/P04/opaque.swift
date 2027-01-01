protocol P<E> { associatedtype E }; protocol Q {}
struct A<T>: P, Q { typealias E = T }
func f1() -> some P { A<Int>() }
func f2() -> (some P, some Q) { (A<Int>(), A<Int>()) }
func f4<T>(_ t: T) -> some P { A<T>() }
func f5() -> [some P & Q] { [A<Int>()] }
func f6() -> (some P)? { Optional(A<Int>()) }
var v1: some P { A<Int>() }
let v2: some P = A<Int>()
struct S { var s: some Q { A<Int>() }; subscript(i: Int) -> some Q { A<Int>() }; let l: some Q = A<Int>(); static func st() -> some P { A<Int>() } }
func f7() -> some Q & P { A<Int>() }
func f8() -> some P<Int> { A<Int>() }
func f9() -> some AnyObject { K() }
class K: Q {}
func g1() -> some K & Q { K() }
func g2(_ x: some Q) -> some Q { x }
