import QuartzCore
setvbuf(stdout, nil, _IONBF, 0)
enum Bad: Error { case low, seven }
final class Tag { let s: String; init(_ s: String) { self.s = s; print("+", s) }; deinit { print("-", s) } }
func show(_ s: String, _ c: C?) { print(s, c?.n ?? -99, c.map { type(of: $0) == D.self } ?? false) }
for t in [C.self, D.self] as [C.Type] { print(t == D.self) }
show("n", C(n: 3)); show("q", C(q: [1])); show("plain", C(plain: 1)); show("a", C(a: 1)); show("b", C(b: 1)); show("k", C(k: 1)); show("k-", C(k: -1))
show("th", try? C(th: 1)); show("th-", try? C(th: -1)); show("th7", try? C(th: 7)); show("two", C(two: 2)); show("four", C(four: 4)); show("five", C(five: 5)); show("none", C())
show("way0", C(way: 0)); show("way1", C(way: 1)); show("way2", C(way: 2)); show("e", C(e: 2)); show("f", C(f: 2)); show("swift", C(swift: 2))
show("Da", D(a: 1)); show("Db", D(b: 1)); show("Dk", D(k: 1)); show("Dk-", D(k: -1)); show("Dth-", try? D(th: -1)); show("De", D(e: 4)); show("D", D()); show("Dplain", D(plain: 1))
print(F(m: 4).n, (try? F(tm: 1))?.n ?? -1, (try? F(tm: -1))?.n ?? -1)
show(9, Pane(side: 6)); show(8, Pane(half: 6)); show(7, Pane(maybe: 1)); show(6, Pane(maybe: -1))
func show(_ n: Int, _ p: Pane?) { print(n, p?.frame.width ?? -1, p?.opacity ?? -1) }
print(vals())
