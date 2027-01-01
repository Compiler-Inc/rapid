enum Oops: Error { case a }
func f() throws -> Int { 3 }
func g() throws(Oops) -> Int { 3 }
let v = try f()
try print(g() + v)
