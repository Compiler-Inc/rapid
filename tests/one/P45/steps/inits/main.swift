enum Bad: Error { case bad }
func check(_ n: Int) throws { if n > 10 { throw Bad.bad } }
struct Part: ~Copyable { let n: Int; init(_ n: Int) { self.n = n; print("+\(n)", terminator: " ") }; deinit { print("-\(n)", terminator: " ") } }
struct One: ~Copyable { var a: Part; var b: Part; deinit { print("one", terminator: " ") } }
struct Big: ~Copyable { var a: One; var c: Part }
func line(_ s: String, _ f: () throws -> Void) { print(s, terminator: ": "); do { try f() } catch { print("thrown", terminator: "") }; print() }
for n in [1, 20] {
    line("plain") { let x = One(plain: n); print(x.a.n, terminator: " ") }
    line("early") { let x = try One(early: n); print(x.a.n, terminator: " ") }
    line("after") { let x = try One(after: n); print(x.a.n, terminator: " ") }
    line("twice") { let x = One(twice: n); print(x.a.n, terminator: " ") }
    line("over") { let x = One(over: n); print(x.a.n, terminator: " ") }
    line("big") { let x = Big(plain: n); print(x.c.n, terminator: " ") }
    line("big early") { let x = try Big(early: n); print(x.c.n, terminator: " ") }
}
