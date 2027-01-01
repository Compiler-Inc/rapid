func f(_ x: Int?) -> Int {
    let y = x
    if let x { let x = x + 1; do { let x = "\(x)"; print(x) }; return [1, 2].map { x in x + 1 }.count + x }
    guard let x = y else { let x = 5; return x }
    for x in 0..<x where x > 1 { let y = x; print(y) }
    while let x = [x].first { if x > 0 { break } }
    switch (x, y) { case let (a, b?) where a > b, let (b, a?) where a > b: return a - b; case (let y, _): return y }
}
func order(a: Int, b: Int = 2, _ rest: Int..., c: Int = 4, d: Int) -> Int { a + b + rest.count + c + d }
func jumps(_ n: Int) -> Int {
    var t = 0
    outer: for i in 0..<n { inner: while true { switch i { case 0: continue outer; case 1: fallthrough; case 2: if t > 3 { break outer }; t += 1; break inner; default: break }; t += 1; if t > 9 { break } } }
    one: do { if t > 2 { break one }; t += 1 }
    two: if t > 1 { break two } else { t = 1 }
    return t
}
print(f(3), order(a: 1, d: 2), order(a: 1, 7, 8, d: 2), jumps(5))
