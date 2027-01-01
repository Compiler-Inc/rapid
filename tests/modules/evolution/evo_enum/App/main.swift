import Lib
func text(_ s: State) -> String {
  switch s { case .idle: return "idle"; case .busy(let n): return "busy \(n)"; case .named(let s, let n): return "named \(s) \(n)"
  @unknown default: return "new" } }
func two(_ t: Two) -> Int { switch t { case .a: return 0; case .b(let n): return n } }
func go() { for i in 0..<4 { print(text(current(i))) }
  let mine: [State] = [.idle, .busy(8), .named("q", 1)]; for m in mine { print(text(m)) }
  if case .busy(let n) = mine[1] { print(n) }; print(two(.a), two(.b(6))) }
go()
