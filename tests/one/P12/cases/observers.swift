// library
class Gauge {
  var level: Int = 0 { willSet { check(newValue) } didSet { level = oldValue } }
  var other: Int
  init(_ o: Int) { other = o; level = o }
  convenience init() { self.init(1); level = 2 }
  func check(_ x: Int) { level = x; other += x }
  deinit { level = other }
  func from(_ g: Gauge) { g.level = other }
}
struct Dial {
  var turn: Int { didSet { turn = oldValue } }
  let fixed: Int
  init(_ t: Int) { turn = t; fixed = t }
  init() { self.init(1); turn = 2 }
  mutating func set(_ t: Int) { turn = t }
}
