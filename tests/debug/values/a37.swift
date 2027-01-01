func loops() -> Int { var n = 0; outer: for i in 0..<4 { for j in stride(from: 0, to: 4, by: 2) { if i == j { continue outer }; let p = i * j; n += p } }; repeat { let k = n; n = k + 1 } while n < 9; defer { let z = n; print("d", z) }; return n }
@main struct M { static func main() { print(loops()) } }
