// library
struct Box {
  var n: Int
  let k: Int
  static func make() -> Box { return make() }
  func get() -> Int { return n }
  mutating func set() { n = k }
  mutating func both(_ o: Box) { self.set(); n = o.n }
  var twice: Int { return get() }
  init(_ x: Int) { n = x; k = x }
}
class Base {
  var v: Int
  final var w: Int
  init(_ x: Int) { v = x; w = x }
  func run() -> Int { return v }
  final func still() -> Int { return w }
}
class Derived: Base {
  override func run() -> Int { return super.run() }
}
func use(_ b: Box, _ c: Base) -> Int { return b.twice }
func object(_ c: Base) -> Int { return c.run() }
func write(_ c: Base) { c.v = c.w }
func bare(_ c: Base) -> () -> Int { return c.run }
func made() -> Box { return Box(1) }
struct Short { subscript(i: Int) -> Int { return i } }
func short(_ s: Short, _ i: Int) -> Int { return s[i] }
