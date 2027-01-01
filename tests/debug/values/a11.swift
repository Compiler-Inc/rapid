enum Fail: Error { case bad(Int) }
func risky(_ n: Int) throws -> Int { if n > 2 { throw Fail.bad(n) }; let ok = n * 2; return ok }
@main struct M { static func main() { do { let v = try risky(1); print(v); _ = try risky(5) } catch Fail.bad(let code) { print("bad", code) } catch { print(error) } } }
