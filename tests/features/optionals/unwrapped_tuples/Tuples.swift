func f() -> (x: Int, y: String)? { (1, "a") }
func g() -> (Int, String)? { (1, "a") }
func h() throws -> (x: Int, y: (p: Int, q: String))? { nil }
struct R { var v: (x: Int, y: String)?; var o: Optional<(x: Int, y: String)>? }
func t1() -> Int { if let (a, b) = f() { return a + b.count }; return 0 }
func t2() -> Int { guard let (x, y) = f() else { return 0 }; return x + y.count }
func t3() throws -> Int { while let (a, (b, c)) = try h() { return a + b + c.count }; return 0 }
func t4(_ r: R) -> Int { if let (a, b) = r.v { return a + b.count }; return 0 }
func t5() -> Int { if let (x: a, y: b) = f() { return a + b.count }; return 0 }
func t6(_ r: R?) -> Int { if let (a, _) = r?.v { return a }; return 0 }
func t7() -> Int { if let (a, b) = f() ?? g() { return a + b.count }; return 0 }
func t8() -> Int { if let (a, b) = [f()][0] { return a + b.count }; return 0 }
func t9() -> Int { if case let (a, b)? = f() { return a + b.count }; return 0 }
func u1() -> Int { let q = f(); if let (a, b) = q { return a + b.count }; return 0 }
func u2() -> Int { if let (a, b) = (f()) { return a + b.count }; return 0 }
func u3() -> Int { if var (a, b) = f() { a += 1; b += "x"; return a + b.count }; return 0 }
struct Reader { var n: Int; mutating func next() throws -> (field: Int, wire: Int)? { n -= 1; return n < 0 ? nil : (n, n) } }
func read() throws -> [Int] {
    var r = Reader(n: 4), out: [Int] = []
    while let (field, wire) = try r.next() { guard field == 3, wire == 3 else { out.append(-field); continue }; out.append(field) }
    return out
}
