struct Point { var x: Double; var y: Double;
func length() -> Double { let sq = x * x + y * y; return sq.squareRoot() }
mutating func move(by d: Double) { let old = x; x = old + d; y += d } }
@main struct M { static func main() { var p = Point(x: 3, y: 4); p.move(by: 1); print(p.length() > 5) } }
