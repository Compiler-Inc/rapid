import Darwin
func shadow(_ x: Int) -> Int { let y = x + 1; do { let y = y * 10; sync(); let x = y; sync(); print(x, y) }; for y in 0..<2 { let x = y; sync(); print(x) }; sync(); return y }
func change(_ a: inout Int, _ s: inout [String]) { let old = a; a = old + 1; s.append("n\(old)"); sync() }
@main struct M { static func main() { print(shadow(2)); var a = 1; var s: [String] = []; change(&a, &s); print(a, s) } }
