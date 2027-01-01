// What tools/sil_to_ir.c has a function of its own for, and the types that need more than a name. forms.sil is the output
// of the stock compiler for this file; see sil_to_ir_test.c.
import Foundation

protocol Holder { associatedtype Item; var item: Item { get } }
protocol NamedHolder: Holder where Item: Comparable { func rank(_ other: Item) -> Bool }
struct Crate<T: Comparable>: NamedHolder {
    var item: T
    func rank(_ other: T) -> Bool { item < other }
}
func ranks<H: NamedHolder>(_ h: H, _ x: H.Item) -> Bool { h.rank(x) && h.item < x }
func open(_ h: any NamedHolder) -> Bool { ranks2(h) }
func ranks2(_ h: some NamedHolder) -> Bool { h.rank(h.item) }

enum Load { case empty, one(Int), two(Int, any AnyObject) }
enum Failure: Error { case bad }
func weight(_ l: Load) -> Int {
    switch l {
    case .empty: return 0
    case .one(let n): return n
    case .two(let n, _): return n
    }
}

func pair(_ n: Int, _ o: AnyObject) throws -> (Int, AnyObject) {
    if n == 0 { throw Failure.bad }
    return (n, o)
}
func usePair(_ o: AnyObject) throws -> AnyObject {
    let (_, second) = try pair(1, o)
    return second
}
func wholePair(_ o: AnyObject) throws -> (Int, AnyObject) { try pair(2, o) }
func nothing() throws {}
func useNothing() { try? nothing() }

func counter() -> () -> Int {
    var n = 0
    return { n += 1; return n }
}
func runs(_ body: (Int) -> Int, _ kept: @escaping (Int) -> Int) -> Int { body(kept(1)) }
func runsIt(_ k: Int) -> Int { runs({ $0 + k }, { $0 }) }
func mapped<A, B>(_ a: A, _ f: (A) -> B) -> B { f(a) }
func mapsIt() -> Int { mapped(true) { $0 ? 1 : 2 } }

class Base {
    var count = 0
    weak var friend: Base?
    unowned(unsafe) var parent: Base
    init(_ p: Base) { parent = p }
    func size() -> Int { count }
}
final class Derived: Base {
    override func size() -> Int { super.size() + 1 }
}
func casts(_ x: Any, _ b: Base) -> Int {
    if let n = x as? Int { return n }
    if let d = b as? Derived { return d.size() }
    return (b as! Derived).count + (x as! Int)
}
@objc protocol Bell {
    func ring() -> Int
    func hang(_ then: () -> Void)
    @objc optional func loud() -> Bool
}
func rings(_ b: any Bell) -> Int {
    b.hang {}
    return b.loud?() == true ? 2 : b.ring()
}

struct Cage {
    var cells: [Int]
    var corner: Int {
        _read { yield cells[0] }
        _modify { yield &cells[0] }
    }
    subscript(i: Int) -> Int { cells[i] }
}
func bump(_ g: inout Cage) { g.corner += 1 }
func path(_ i: Int) -> KeyPath<Cage, Int> { \Cage.[i] }

let limit = 7
nonisolated(unsafe) var level = limit
func raise() -> Int { level += limit; return level }

func each<each T>(_ x: repeat each T, by f: (Any) -> Void) { repeat f(each x) }
func tuple<each T>(_ x: repeat each T) -> (repeat each T) { (repeat each x) }

func shape() -> some Comparable { 3 }
struct Shaped { var body: some Comparable { shape() } }
func compares() -> Bool { let s = Shaped().body; return s == s }

struct Token: ~Copyable { let id: Int }
func kept<T: ~Copyable>(_ x: borrowing T) {}

actor Till { var sum = 0; func add(_ n: Int) -> Int { sum += n; return sum } }
func pays(_ t: Till) async -> Int { await t.add(2) }
nonisolated(nonsending) func stays() async {}
func kind(_ x: Any) -> Any.Type { type(of: x) }
func sign(_ n: Int8) -> Bool? { n == 0 ? nil : n > 0 }
func eachOf() { each(1, true) { _ in } }
func eachOfTwo<A, B>(_ a: A, _ b: B) -> (A, B) { tuple(a, b) }
