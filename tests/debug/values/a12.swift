func shadow(_ x: Int) -> Int { let y = x + 1; do { let y = y * 10; let x = y; print(x, y) }; for y in 0..<2 { let x = y; print(x) }; return y }
@main struct M { static func main() { print(shadow(2)) } }
