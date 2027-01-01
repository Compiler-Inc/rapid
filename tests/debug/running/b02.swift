import Darwin
struct Point { var x: Double; var y: Double
func length() -> Double { let sq = x * x + y * y; sync(); return sq }
mutating func move(by d: Double) { let old = x; x = old + d; sync() } }
@main struct M { static func main() { var p = Point(x: 3, y: 4); p.move(by: 1); let l = p.length(); sync(); print(l) } }
