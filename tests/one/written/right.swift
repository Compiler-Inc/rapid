// ---- mc04
@freestanding(expression) @attached(member) macro q() -> Int = #externalMacro(module: "N", type: "Q")
// ---- mc07
@freestanding(expression) macro q() -> Int = #line
// ---- mc08
@freestanding(expression) macro r(_ x: Int) -> Int = #externalMacro(module: "N", type: "Q"); @freestanding(expression) macro q(_ x: Int) -> Int = #r(x)
// ---- mc19
@freestanding(expression) macro q(_ x: inout Int) -> Int = #externalMacro(module: "N", type: "Q")
// ---- pk02
func f<each T>(_ t: repeat (each T).Type) {}
// ---- pk05
func f<each T>(_ t: repeat each T) where repeat each T: Equatable {}
// ---- pk08
func f<each T: Sequence>(_ t: repeat each T, u: repeat (each T).Element) {}
// ---- pk09
func f<each T>(_ t: repeat Array<each T>) {}
// ---- pk16
struct S<each T> {}; extension S { func g(_ x: repeat each T) {} }
// ---- pk33
func f<each T>(_ t: repeat each T) { _ = (repeat (each T).self) }
// ---- pk36
struct S<each T, U> { init(_ u: U) {} }; let s = S<Int, String, Bool>(true)
// ---- pk38
class C<each T> { class D<each U> {} }
// ---- pk39
func f<each T>(_ x: (repeat each T), _ y: (Int, repeat each T, repeat each T)) {}
// ---- vg02
struct S<let N: Int> {}; let a: S<-3>? = nil
// ---- vg13
struct S<let N: Int> {}; func f<let M: Int>(_ x: S<M>) -> Int { M }; let v = f(S<7>())
// ---- vg17
let a: [3 of Int] = [1, 2, 3]
// ---- vg18
struct S<let N: Int> { static var n: Int { N }; var t: Any.Type { type(of: N) } }
// ---- cf05
import CoreGraphics
func f(_ a: Any) -> CGColor { a as! CGColor }
func g(_ a: Any) -> Bool { a is CGColor }
func h(_ a: [Any]) -> [CGColor]? { a as? [CGColor] }
func i(_ a: CGColor) -> CGColor? { a as? CGColor }
// ---- cf06
import Foundation
func f(_ a: String, _ b: [Any], _ c: Int) { print((a as? CFString) as Any, (b as? CFArray) as Any, (c as? CFNumber) as Any) }
// ---- pt08
func one(_ f: ((Int, Int)) -> Int) -> Int { f((1, 2)) }
func f() -> [Int] { [one { a, b in a * b }, one({ $0 * $1 }), one(({ a, b in a + b }))] + [1: 2].map { $0 + $1 } }
// ---- pt09
@propertyWrapper struct W<T> { var wrappedValue: T }
struct A { @W var f: ((Int, Int)) -> Int = { a, b in a * b } }
// ---- re03
func reasync() {}
func f() { reasync() }
// ---- cp03
func g<T: ~Copyable>(_ t: T.Type) {}
func f(_ t: any (~Copyable).Type, _ u: Any.Type) { g(t); g(u) }
// ---- nc11
struct T: ~Copyable { let n: Int }
func c<V: ~Copyable>(_ v: borrowing V) {}
struct S<let N: Int> { let a: Int }
func f() -> Int { c(T(n: 1)); c(1); return MemoryLayout<T>.size + MemoryLayout<S<3>>.size }
// ---- br01
struct S { var n = 1 }
func look<V: ~Copyable, R>(_ v: borrowing V, _ how: (borrowing V) -> R) -> R { how(v) }
func f() -> [S] { let g: (borrowing S) -> S = { $0 }; return [look(S()) { $0 }, look(S()) { x in let y = x; return y }, g(S())] }
// ---- di16
struct U: ~Copyable { let n = 1 }
func eat(_ u: consuming U) {}
struct T: ~Copyable { let u = U()
  deinit {
    eat(u)
  }
}
// ---- di13
struct Stamp: ~Copyable { let x = 2; deinit { _ = self } }
// ---- di14
struct Stamp: ~Copyable { let x = 2; deinit { read(self) } }
func read(_ x: borrowing Stamp) {}
// ---- di15
class Stamp { let x = 2; deinit { take(self) } }
func take(_ value: consuming Stamp) {}
// ---- np06
struct Stamp: ~Copyable { let x = 2 }
func save<each A>(_ a: repeat each A) {}
func run() { save(); save(true, Stamp.self, 2) }
// ---- np07
func save<each A>(_ a: repeat each A) {}
func run<each T>(_ t: repeat each T) { save(repeat each t) }
// ---- nt02
func run<T: ~Copyable>(_ x: T.Type) -> any (~Copyable).Type { x }
// ---- nt03
struct Stamp: ~Copyable { let x = 2 }
func run() -> Any.Type { Stamp.Type.self }
// ---- ne05
func take<T: ~Escapable>(_ x: consuming T) -> Int { 7 }
func use<V: ~Escapable>(_ x: consuming V) -> Int { take(x) }
// ---- ne07
func take<T: ~Escapable>(_ x: T.Type) -> any (~Escapable).Type { x }
// ---- nt10
struct T: ~Copyable { let n = 1 }
func f() -> Any {
  T.self
}
// ---- nd09
func outer(_ x: Int) { func local(_ y: Int = x) {} }
// ---- nd14
struct Stamp: ~Copyable { let x = 2 }
func read<V: ~Copyable>(_ v: borrowing V) -> Int { 2 }
struct Container { let n = read(Stamp()) }
func use(_ a: Int = read(Stamp())) {}
// ---- np13
struct Stamp: ~Copyable { let x = 2 }
struct Box<T: ~Copyable> {}
func run() { let p: Box<Stamp>? = nil; _ = p }
// ---- nd16
func outer<T>(_ x: T) { func local(_ y: T = x) {} }
// ---- nd17
func outer() { let x = 1; func local(_ y: Int = x) {} }
// ---- nd18
func outer() { func local(_ y: @autoclosure () -> Int = 1) {} }
