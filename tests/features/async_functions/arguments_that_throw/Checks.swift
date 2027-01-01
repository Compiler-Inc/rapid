struct TooLarge: Error { let n: Int }
func number(_ n: Int) throws -> Int { if n > 2 { throw TooLarge(n: n) }; return n }
func lateNumber(_ n: Int) async throws -> Int { if n > 2 { throw TooLarge(n: n) }; return n }
func yes(_ n: Int) throws -> Bool { if n > 2 { throw TooLarge(n: n) }; return n > 0 }
func take(_ c: Bool, _ v: @autoclosure () throws -> Int) rethrows -> Int { c ? try v() : 0 }
func pass(_ v: @autoclosure () throws -> Int) rethrows -> Int { try take(true, v()) }
struct Label { var a = "a", b = "b", c = "c", d = 4 }
func label(_ n: Int) throws -> Label { if n > 2 { throw TooLarge(n: n) }; return Label(d: n) }
