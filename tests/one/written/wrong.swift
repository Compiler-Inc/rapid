// ---- mc01 1:33
@freestanding(expression) macro q() -> Int
// ---- mc02 1:44
struct S { @freestanding(expression) macro q() -> Int = #externalMacro(module: "N", type: "Q") }
// ---- mc03 1:29
@attached(member) macro q() -> Int = #externalMacro(module: "N", type: "Q")
// ---- mc05 1:60
@freestanding(expression) @freestanding(declaration) macro q() -> Int = #externalMacro(module: "N", type: "Q")
// ---- mc06 1:46
@freestanding(expression) macro q() -> Int = 5
// ---- mc09 1:54
@freestanding(expression) macro q(_ x: Int) -> Int = #externalMacro(module: "N")
// ---- mc27 1:15
@freestanding(codeItem) macro q() = #externalMacro(module: "N", type: "Q")
// ---- mc28 1:11
@attached(preamble) macro q() = #externalMacro(module: "N", type: "Q")
// ---- pk01 1:26
typealias A<each T, each U> = (repeat each T)
// ---- pk03 1:28
func f<each T>(_ t: repeat each T.Type) {}
// ---- pk04 1:47
func f<each T>(_ t: repeat each T) where each T: Equatable {}
// ---- pk06 1:42
func f<each T>(_ t: repeat each T) where T: Equatable {}
// ---- pk07 1:56
func f<each T: Sequence>(_ t: repeat each T, u: repeat each T.Element) {}
// ---- pk10 1:34
func f<each T>(_ t: repeat Array<T>) {}
// ---- pk11 1:23
func f<T>(_ t: repeat each T) {}
// ---- pk12 1:23
func f<T>(_ t: repeat each Int) {}
// ---- pk13 1:27
struct S<each T> { var x: repeat each T }
// ---- pk14 1:51
struct S<each T> { var x: (repeat each T); var y: T }
// ---- pk15 1:48
struct S<each T> {}; extension S { func g(_ x: T) {} }
// ---- pk17 1:39
func f<each T>(_ t: repeat each T) -> repeat each T { fatalError() }
// ---- pk18 1:40
func f<each T>(_ t: repeat each T) -> [repeat each T] { fatalError() }
// ---- pk19 1:39
struct G<X> {}; func f<each T>(_ t: G<repeat each T>) {}
// ---- pk20 1:49
struct G<each X> {}; func f<each T>(_ t: G<each T>) {}
// ---- pk21 1:44
struct G<each X> {}; func f<each T>(_ t: G<T>) {}
// ---- pk22 1:6
enum E<each T> { case a(repeat each T) }
// ---- pk23 1:46
func f<each T, each U>(_ t: repeat each T, _ u: repeat each U) {}
// ---- pk40 1:36
func f<each T>(x: repeat each T, _ y: Int) {}
// ---- vg01 1:13
struct S<T: Int> {}
// ---- vg03 1:17
struct S<let N: UInt8> {}
// ---- vg04 1:14
struct S<let N> {}
// ---- vg05 1:31
struct S<let N: Int> { let x: N }
// ---- vg06 1:32
struct S<let N: Int> { let x: [N] }
// ---- vg09 1:45
struct S<let N: Int> {}; extension S where N: Equatable {}
// ---- vg10 1:46
struct S<let N: Int> {}; extension S where N == Int {}
// ---- vg11 1:37
struct S<T> {}; extension S where T == 2 {}
// ---- vg12 1:41
struct S<let N: Int> {}; func f<T>(_ x: S<T>) {}
// ---- vg14 1:41
struct S<T> {}; func f<let M: Int>(_ x: S<M>) {}
// ---- vg16 1:46
struct S<let N: Int> {}; let k = 3; let a: S<k>? = nil
// ---- vg20 1:74
protocol P { associatedtype A }; struct S<let N: Int>: P { typealias A = N }
// ---- cf01 2:34
import CoreGraphics
func f(_ a: Any) -> CGColor? { a as? CGColor }
// ---- cf02 2:37
import CoreGraphics
func f(_ a: CGColor) -> CGPath? { a as? CGPath }
// ---- cf03 2:48
import CoreGraphics
func f(_ a: [String: Any]) { if let c = a["x"] as? CGColor { print(c) } }
// ---- cf04 2:52
import CoreGraphics
func f(_ a: [Any]) -> [CGPath] { a.compactMap { $0 as? CGPath } }
// ---- pt01 1:43
func f() { let f: ((Int, Int)) -> Int = { (a, b) in a * b }; print(f((1, 2))) }
// ---- pt02 1:47
func f() { let f: ((x: Int, y: Int)) -> Int = { $0 * $1 }; print(f((1, 2))) }
// ---- pt04 1:43
struct S { var f: ((Int, Int)) -> Int { { a, b in a * b } } }
// ---- pt05 1:69
func f(_ g: (((Int, Int)) -> Int)?) -> ((Int, Int)) -> Int { g ?? { a, b in a * b } }
// ---- pt06 1:48
struct S { lazy var f: ((Int, Int)) -> Int = { a, b in a * b } }
// ---- pt07 1:53
func f() -> [String: ((Int, Int)) -> Int] { ["a": { a, b in a * b }] }
// ---- cp01 2:37
func g<T>(_ t: T.Type) {}
func f(_ t: any (~Copyable).Type) { g(t) }
// ---- cp02 2:50
func g<T: ~Copyable>(_ t: T.Type) {}
func f(_ t: any (~Copyable & ~Escapable).Type) { g(t) }
// ---- inv01 2:13
struct Box<T> {}
func bad<T: ~Copyable>(
  _ x: Box<T>
) {}
// ---- inv02 3:13
typealias Loose = ~Escapable
struct Box<T> {}
func bad<T: Loose>(
  _ x: Box<T>.Type
) {}
// ---- inv03 5:10
typealias Loose = ~Escapable
struct Box<T> {}
func bad<T>(
  _ x: Box<T>
) where T: Loose {}
// ---- inv04 4:15
typealias Loose = ~Escapable
struct Box<T> {}
struct Outer<T: Loose> {
func bad(_ x: Box<T>) {}
}
// ---- inv05 3:13
typealias Loose = ~Copyable
struct Box<T> {}
func bad<T: Loose>(_ x: (Box<T>) -> Void) {}
// ---- inv06 3:13
typealias Loose = ~Escapable
struct Box<T> {}
func bad<T: Copyable & Loose>(_ x: Box<T>) {}
// ---- nc01 3:12
struct T: ~Copyable { let n: Int }
func g<V>(_ v: V) {}
func f() { g(T(n: 1)) }
// ---- nc02 3:16
struct T: ~Copyable { let n: Int }
struct B<V> { init(_ v: V) {} }
func f() { _ = B(T(n: 1)) }
// ---- nc03 3:16
struct T: ~Copyable { let n: Int }
struct B { func m<V>(_ v: V) {} }
func f() { B().m(T(n: 1)) }
// ---- nc05 2:20
struct T: ~Copyable { let n: Int }
func f() { let a = [T(n: 1)]; _ = a }
// ---- nc06 2:41
struct T: ~Copyable { let n: Int }
func f(_ t: consuming T) { let a: Any = t; _ = a }
// ---- nc07 2:18
struct T: ~Copyable { let n: Int }
func f() { print(T(n: 1)) }
// ---- nc08 1:67
struct T: ~Copyable { let n: Int; consuming func g() {}; deinit { g() } }
// ---- nc09 2:42
func g<V>(_ v: V) {}
func f<V: ~Copyable>(_ v: consuming V) { g(v) }
// ---- nc10 3:43
struct T: ~Copyable { let n: Int }
func g<V>(_ v: V) {}
func f() { let f: (borrowing T) -> Void = g; f(T(n: 1)) }
// ---- br02 3:30
struct S { var n = 1 }
func look<V: ~Copyable, R>(_ v: borrowing V, _ how: (borrowing V) -> R) -> R { how(v) }
func f() -> S { look(S()) { (x: borrowing S) in x } }
// ---- di12 3:13
struct T: ~Copyable { let n = 1
  deinit {
    let x = self
    _ = x.n
  }
}
// ---- di08 4:9
func eat<V: ~Copyable>(_ v: consuming V) {}
struct T: ~Copyable { let n = 1
  deinit {
    eat(self)
  }
}
// ---- di09 3:23
struct T: ~Copyable { let n = 1
  deinit {
    let h = Holder(t: self)
    _ = h.t.n
  }
}
struct Holder: ~Copyable { let t: T }
// ---- di10 4:12
nonisolated(unsafe) var last: T? = nil
struct T: ~Copyable { let n = 1
  deinit {
    last = self
  }
}
// ---- di11 5:8
prefix operator <<<
prefix func <<< (_ t: consuming T) {}
struct T: ~Copyable { let n = 1
  deinit {
    <<<self
  }
}
// ---- di01 1:55
struct Stamp: ~Copyable { let x = 2; deinit { let _ = self } }
// ---- di02 1:63
struct Stamp: ~Copyable { let x = 2; deinit { let _ = consume self } }
// ---- di03 2:62
enum Sink: ~Copyable { case token(Stamp) }
struct Stamp: ~Copyable { let x = 2; deinit { _ = Sink.token(self) } }
// ---- di04 1:65
struct Stamp: ~Copyable { let x = 2; deinit { _ = Optional.some(self) } }
// ---- di05 1:51
struct Stamp: ~Copyable { let x = 2; deinit { _ = self as (any ~Copyable) } }
// ---- di06 1:64
struct Stamp: ~Copyable { let x = 2; deinit { _ = self.x > 1 ? self : Stamp() } }
// ---- di07 1:63
struct Stamp: ~Copyable { let x = 2; deinit { if case let x = self { _ = x } } }
// ---- np01 3:14
struct Stamp: ~Copyable { let x = 2 }
func save<each A>(_ a: repeat each A) {}
func run() { save(true, Stamp(), 2) }
// ---- np02 3:18
struct Stamp: ~Copyable { let x = 2 }
struct P<each A> {}
func run() { _ = P<Int, Stamp>() }
// ---- np03 3:18
struct Stamp: ~Copyable { let x = 2 }
struct P<each A> {}
func run() { _ = P<Int, Stamp>.self }
// ---- np04 3:15
struct Stamp: ~Copyable { let x = 2 }
struct P<each A> {}
func run(_ x: P<Int, Stamp>) {}
// ---- np05 3:18
struct Stamp: ~Copyable { let x = 2 }
struct P { init<each A>(all: repeat each A) {} }
func run() { _ = P(all: Stamp()) }
// ---- np08 3:21
struct Stamp: ~Copyable { let x = 2 }
struct P<each A> {}
func run() { let p: P<Int, Stamp>? = nil; _ = p }
// ---- nt01 1:51
func run<T: ~Copyable>(_ x: T.Type) -> Any.Type { x }
// ---- nt04 3:32
struct Stamp: ~Copyable { let x = 2 }
func make() -> Stamp.Type { Stamp.self }
func run() -> () -> Any.Type { make }
// ---- nt05 3:38
struct Stamp: ~Copyable { let x = 2 }
func see(_ t: Any.Type) {}
func run() -> (Stamp.Type) -> Void { see }
// ---- ne01 1:68
func outer() { func leak<T: ~Escapable>(_ x: consuming T) -> Any { x } }
// ---- ne02 1:77
func outer<U>(_ y: U) { func leak<T: ~Escapable>(_ x: consuming T) -> Any { x } }
// ---- ne03 2:68
func accepts<U>(_ x: U) {}
func run<T: ~Escapable>(_ t: consuming T) { let fun: (T) -> Void = accepts; fun(t) }
// ---- ne04 2:45
func accepts<U>(_ x: U) {}
func run<T: ~Escapable>(_ t: consuming T) { accepts(t) }
// ---- ne06 1:53
func take<T: ~Escapable>(_ x: T.Type) -> Any.Type { x }
// ---- ne08 1:53
func take<T: ~Escapable>(_ x: consuming T) -> Int { [x].count }
// ---- ne09 1:59
func take<T: ~Escapable>(_ x: consuming T) { let a: Any = x; _ = a }
// ---- nt09 3:3
struct T: ~Copyable { let n = 1 }
func f(_ t: borrowing T) -> Any.Type {
  type(of: t)
}
// ---- nt06 3:21
struct T: ~Copyable { let n = 1 }
func f() {
  let x: Any.Type = T.self
  print(x)
}
// ---- nt07 4:7
struct T: ~Copyable { let n = 1 }
func see(_ t: Any.Type) {}
func f() {
  see(T.self)
}
// ---- nt08 4:8
struct T: ~Copyable {}
struct H { var t: Any.Type }
func f() -> H {
  H(t: T.self)
}
// ---- nd05 2:19
struct T: ~Copyable { let n = 1 }
func f(_ a: Any = T()) {}
// ---- nd01 3:16
struct T: ~Copyable { let n = 1 }
struct S {
  let a: Any = T()
}
// ---- nd03 3:11
struct T: ~Copyable { let n = 1 }
struct S {
  let a = [T()].count
}
// ---- nd02 4:11
struct T: ~Copyable { let n = 1 }
func g<V>(_ v: V) -> Int { 1 }
final class K {
  var a = g(T())
}
// ---- nd04 3:19
struct T: ~Copyable { let n = 1 }
func g<V>(_ v: V) -> Int { 1 }
func f(_ a: Int = g(T())) -> Int { a }
// ---- nd06 2:32
struct Stamp: ~Copyable { let x = 2 }
struct Container { let count = [2: Stamp()].count }
// ---- nd07 2:41
struct Stamp: ~Copyable { let x = 2 }
func outer() { func unused(_ arg: Any = Stamp()) {} }
// ---- nd08 2:47
struct Stamp: ~Copyable { let x = 2 }
func outer() { struct Local { let code: Any = Stamp() } }
// ---- nd10 2:38
struct Stamp: ~Copyable {}
func outer() { func local(_ y: Any = Stamp()) {}; local() }
// ---- nd11 3:38
struct Stamp: ~Copyable {}
func read<V>(_ v: V) -> Int { 2 }
func outer() { func local(_ y: Int = read(Stamp())) {} }
// ---- nd12 2:38
struct Stamp: ~Copyable {}
struct Container { let a: Any.Type = Stamp.self }
// ---- nd13 2:28
struct Stamp: ~Copyable {}
func use(_ arg: Any.Type = Stamp.self) {}
// ---- np09 3:21
struct Stamp: ~Copyable { let x = 2 }
struct Box<T> {}
func run() { let p: Box<Stamp>? = nil; _ = p }
// ---- nd15 2:62
struct Stamp: ~Copyable { let x = 2 }
func outer(_ stamp: consuming Stamp) { func local(_ y: Any = stamp) {} }
// ---- np10 3:13
struct Stamp: ~Copyable { let x = 2 }
struct Box<T> {}
func bad(_: Box<Stamp>.Type) {}
// ---- np11 3:14
struct Stamp: ~Copyable { let x = 2 }
struct Box<T> {}
func bad(_: (Box<Stamp>) -> Void) {}
// ---- np12 3:19
struct Stamp: ~Copyable { let x = 2 }
struct Box<T> {}
func bad(_: () -> Box<Stamp>) {}
