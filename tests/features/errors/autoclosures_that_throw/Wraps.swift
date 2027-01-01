enum Bad: Error { case n(Int) }
func ask(_ n: Int) throws -> Int { if n < 0 { throw Bad.n(n) }; return n }
func safe<T>(_ x: @autoclosure () throws -> T) -> String { do { return "\(try x())" } catch { return "caught \(error)" } }
func pick<T>(_ c: Bool, _ x: @autoclosure () throws -> T, _ y: T) rethrows -> T { c ? try x() : y }
func typed(_ x: @autoclosure () throws(Bad) -> Int) throws(Bad) -> Int { try x() + 1 }
