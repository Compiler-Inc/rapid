struct Money { var cents: Int }
func + (a: Money, b: Money) -> Money { return Money(cents: a.cents + b.cents) }
func * (a: Money, b: Int) -> Money { return Money(cents: a.cents * b) }
prefix func - (a: Money) -> Money { return Money(cents: -a.cents) }
struct Vec {
    var x: Double
    static func + (a: Vec, b: Vec) -> Vec { return Vec(x: a.x + b.x) }
    static func * (a: Double, b: Vec) -> Vec { return Vec(x: a * b.x) }
    static func += (a: inout Vec, b: Vec) { a.x += b.x }
}
struct Meters: Comparable {
    var v: Int
    static func < (a: Meters, b: Meters) -> Bool { return a.v < b.v }
}
enum Side { case left, right }
let m = Money(cents: 1), p = Vec(x: 1), q = Meters(v: 1)
let o01 = m + m
let o02 = m * 3
let o03 = m + m * 2
let o04 = -m
let o05 = p + p
let o06 = 2 * p
let o07 = 1 + 2
let o08 = q < q
let o09 = q == q
let o10 = q >= q
let o11 = Side.left == Side.right
let o12 = Side.left != .right
let o13 = 2.0 * 3 * p
func grow() { var r = p; r += p }
func print(_ m: Money) -> Int { return m.cents }
let o14 = print(m)
func shown() { print("x"); print(1, 2) }
