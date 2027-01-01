// library
class Base {
  var v: Int
  init(_ x: Int) { v = x }
  convenience init() { self.init(1) }
  class func make() -> Int { return 2 }
}
class Derived: Base {
  var own: Int
  init(own: Int) { self.own = own; super.init(own) }
}
protocol Maker { init(); static func make() -> Self }
struct S { var n: Int; func run(_ a: Int) -> Int { return n }; func callAsFunction(_ a: Int) -> Int { return a } }
enum E { case plain, holds(Int) }
func new(_ x: Int) -> Base { return Base(x) }
func meta() -> Base.Type { return Base.self }
func dynamic(_ t: Base.Type) -> Int { return t.make() }
func generic<T: Maker>(_ t: T.Type) -> T { return T.make() }
func made<T: Maker>(_ t: T.Type) -> T { return t.init() }
func unbound() -> (S) -> (Int) -> Int { return S.run }
func bound(_ s: S) -> (Int) -> Int { return s.run }
func called(_ s: S) -> Int { return s(3) }
func maker() -> (Int) -> E { return E.holds }
func compare<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }
