// A macro as a default argument means the place of the call, as #line and #column do.
import Testing
func h(_ n: Int = 0, p: SourceLocation = #_sourceLocation, line: Int = #line, column: Int = #column, _ f: () -> Void = {}) -> String { "at \(p.line):\(p.column) \(line):\(column)" }
struct S { let t: String
  init(p: SourceLocation = #_sourceLocation, line: Int = #line, column: Int = #column) { t = "at \(p.line):\(p.column) \(line):\(column)" }
  subscript(i: Int, p: SourceLocation = #_sourceLocation, line: Int = #line, column: Int = #column) -> String { "at \(p.line):\(p.column) \(line):\(column)" }
  func m(p: SourceLocation = #_sourceLocation, line: Int = #line, column: Int = #column) -> S { print("at \(p.line):\(p.column) \(line):\(column)"); return self } }
enum C { case a(SourceLocation = #_sourceLocation) }
@Test func places() {
print(h(1))
print(h (1))
print(h
 { })
print(h(
   2) { })
let s = S()
print(s.t, s[4], s [5])
let r = s
  .m()
  .m (
  )
let q: S = .init()
print(q.t, S.init().t)
let f: (Int) -> String = { h($0) }
print(f(1), [1].map { h($0) })
if case .a(let p) = C.a() { print("at", p.line, p.column) }
Issue.record("x")
}
