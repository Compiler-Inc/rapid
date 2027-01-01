@main struct M { static func main() { let s = "abc"; let n = s.count; let f: (Int) -> Int = { x in let y = x + n; return y }; print(n, f(1)) } }
