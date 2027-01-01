struct In3 { var a = [1, 2]; var d = ["k": 1]; var s: Set<Int> = [3]; var o: Int? = 4; var n: String? = nil }
final class Node3 { var v: Int; var next: Node3?; weak var back: Node3?; init(_ v: Int) { self.v = v } }
struct Out3 { var i = In3(); var e: Er3 = .bad(code: 3, In3()); var t = (1, x: 2) }
enum Er3: Error { case bad(code: Int, In3), good }
func runDumpAll() { dump(Out3()); dump(Out3(), name: "nm", indent: 2, maxDepth: 2, maxItems: 9)
    var s = ""; dump(In3(), to: &s); print(s.count) ; let a = Node3(1), b = Node3(2); a.next = b; b.next = a; b.back = a
    var t = ""; dump(a, to: &t); print(t.split(separator: "\n").map { $0.split(separator: "#")[0] }) }
