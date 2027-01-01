import Darwin
enum Fail: Error { case bad(Int) }
func risky(_ n: Int) throws -> Int { if n > 2 { sync(); throw Fail.bad(n) }; let ok = n * 2; sync(); return ok }
@main struct M { static func main() { do { let v = try risky(1); print(v); _ = try risky(5) } catch Fail.bad(let code) { sync(); print("bad", code) } catch { print(error) } } }
