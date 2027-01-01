// The source of chains.tt: optional chains, functions in generic storage, changes through `super`, and willSet of a global.
func n() -> Int { return n() }
func fn() -> (Int) -> Int { return fn() }
func bump(_ a: inout Int) {}
final class X { var s: S?; var next: X?; var a: Int; var c: Int { get { return n() } set {} }; init(_ x: Int) { s = nil; next = nil; a = x }; func run() {} }
class C { var a: Int; var c: Int { get { return n() } set {} }; init(_ x: Int) { a = x } }
struct S { var c: X; var i: Int; mutating func change() {} }
struct Box<T> { var v: T; var t: (T, Int); var f: (T) -> T }
func object(_ x: X) { x.s?.c.run() }
func deep(_ x: X) { x.next?.s?.c.next?.a = n() }
func computed(_ x: X) -> Int? { return x.s?.c.c }
func change(_ x: X) { x.s?.change() }
func write(_ x: X) { x.s?.i = n() }
func whole(_ b: inout Box<(Int) -> Int>) { b.v = fn() }
func element(_ b: inout Box<(Int) -> Int>) { b.t.0 = fn() }
func inner(_ b: inout Box<Int>) { b.f = fn() }
func read(_ b: inout Box<(Int) -> Int>) -> (Int) -> Int { return b.t.0 }
class D: C { override var a: Int { didSet { bump(&super.a) } }; override var c: Int { get { return super.c } set { bump(&super.c) } } }
nonisolated(unsafe) var h: Int = n()
nonisolated(unsafe) var g: Int = n() { willSet { bump(&h) } }
func global() { g = n() }
