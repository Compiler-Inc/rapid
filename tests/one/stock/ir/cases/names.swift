// Local types, nested types in extensions, shadowed names, odd names.
struct Outer { struct Inner { var x: Int } }
extension Outer.Inner { protocol Part { associatedtype Item; var item: Item { get } } ; struct Deep: Part { var item: Int } }
func usesPart<P: Outer.Inner.Part>(_ p: P) -> P.Item { p.item }
extension Outer { protocol Q { associatedtype Item; func q() -> Item } }
func usesQ<P: Outer.Q>(_ p: P) -> P.Item { p.q() }
func local() -> Int {
    struct Result { var n: Int }
    let r = Result(n: 3)
    return r.n
}
func local2() -> Int {
    struct Mine { var n: Int }
    return Mine(n: 4).n
}
struct Set<T> { var only: T }
func own(_ s: Set<Int>, _ t: Swift.Set<Int>) -> Int { s.only + t.count }
struct `default` { var `class`: Int }
func quoted(_ d: `default`) -> Int { d.class }
struct Größe { var höhe: Int }
func umlaut(_ g: Größe) -> Int { g.höhe }
class Obs { var level: Int = 0 { didSet { print(level) } }
  @MainActor var on: Int = 1
  private(set) nonisolated(unsafe) var u: Int = 1
  unowned let boss: Obs
  unowned(unsafe) var b2: Obs
  weak var w: Obs?
  lazy var z: Int = 3
  @available(iOS 18, *) final var av: Int = 0
  init(_ o: Obs) { boss = o; b2 = o } }
@MainActor var top: Int = 1
@MainActor func bumpTop() { top += 1 }
struct NC: ~Copyable { var x: Int; mutating func up() { x += 1 }; consuming func gone() {} }
func captured() -> () -> Void { var n = NC(x: 1); return { n.up() } }
enum Big { case a(Int, String), b(x: () -> Void), c }
func big(_ b: Big) -> Int { switch b { case .a(let i, _): return i; case .b(let f): f(); return 0; case .c: return 1 } }
let (g1, g2) = (1, "two")
func both() -> String { g2 + String(g1) }
