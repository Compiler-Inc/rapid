import Foundation
protocol Named { var name: String { get } }
struct A: Named, Codable { var name = "a" }
struct B: Named, Codable { var name = "b"; var n = 2 }
func two(_ x: some Named, _ y: some Named) -> String { x.name + y.name + "\(type(of: x))\(type(of: y))" }
func mixed<T: Named>(_ x: some Named, t: T, _ y: [some Named], z: (some Named)?) -> String { x.name + t.name + y.map(\.name).joined() + (z?.name ?? "-") + "\(T.self)" }
func made(_ f: () -> some Named) -> String { let v = f(); return v.name + "\(type(of: v))" }
func meta(_ t: (some Codable & Sendable).Type, _ d: Data) -> Any? { try? JSONDecoder().decode(t, from: d) }
struct Box<E: Named> { let e: E
  func with(_ o: some Named, _ g: () -> (some Named, some Named)) -> String { let p = g(); return "\(E.self)\(type(of: o))\(type(of: p.0))\(type(of: p.1))" }
  init(_ e: E) { self.e = e }
  init(from o: some Named, e: E) { self.e = e; print("from", type(of: o)) } }
func all() {
    print(two(A(), B()), two(B(), A()))
    print(mixed(A(), t: B(), [A(), A()], z: B()), mixed(B(), t: A(), [B()], z: Optional<A>.none))
    print(made { A() }, made { B() }, made { let b = B(); return b })
    print(meta(A.self, Data(#"{"name":"q"}"#.utf8)) ?? "nil", meta([A].self, Data(#"[{"name":"q"}]"#.utf8)) ?? "nil")
    print(Box(A()).with(B()) { (A(), B()) }, Box(from: B(), e: A()).e.name)
}
