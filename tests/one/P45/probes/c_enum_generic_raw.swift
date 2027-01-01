import Synchronization
struct NC: ~Copyable { let n: Int; init(_ n: Int) { self.n = n }; deinit { print("deinit", n) }; borrowing func look() { print("look", n) } }
func say(_ s: String) { print(s) }
enum E: ~Copyable { case none, one(NC), two(NC, Int)
    consuming func open() { switch consume self { case .none: say("none"); case .one(let x): x.look(); say("one"); case .two(let x, let i): x.look(); print("two", i) } }
    borrowing func peek() { switch self { case .none: say("p none"); case .one(let x): x.look(); case .two(let x, _): x.look() } }
}
enum D: ~Copyable { case a(Int), b }
struct Box<T: ~Copyable>: ~Copyable { var v: T; init(_ v: consuming T) { self.v = v }; consuming func out() -> T { v } }
extension Box: Copyable where T: Copyable {}
struct Holder<T: ~Copyable>: ~Copyable { let v: T; init(_ v: consuming T) { self.v = v }; deinit { print("holder") } }
func pass<T: ~Copyable>(_ x: consuming T) -> T { x }
func borrow<T: ~Copyable>(_ x: borrowing T, _ f: (borrowing T) -> Void) { f(x) }
func drop<T: ~Copyable>(_ x: consuming T) { say("drop") }
func swapIn<T: ~Copyable>(_ x: inout T, _ y: consuming T) { x = y; say("swapped in") }
func optional(_ n: Int) { var x: NC? = NC(n); if let y = x.take() { y.look() }; say("opt"); x = NC(n + 1); say("opt2") }
protocol P: ~Copyable { borrowing func p(); consuming func q() }
extension NC: P { borrowing func p() { print("p", n) }; consuming func q() { print("q", n) } }
func viaP<T: P & ~Copyable>(_ x: consuming T) { x.p(); x.q(); say("viaP") }
final class Counter: Sendable { let m = Mutex<[Int]>([]); let a = Atomic<Int>(0)
    func add(_ i: Int) { m.withLock { $0.append(i) }; a.add(i, ordering: .relaxed) } }
func locks() { let c = Counter(); c.add(1); c.add(2); print(c.m.withLock { $0 }, c.a.load(ordering: .relaxed)); let m = Mutex(5); print(m.withLock { $0 += 1; return $0 }) }
do {
    E.none.open(); E.one(NC(1)).open(); E.two(NC(2), 7).open(); let e = E.one(NC(3)); e.peek(); say("e")
    _ = D.a(1); let d = D.b; _ = d
    let b = Box(NC(4)); say("b"); b.out().look(); let c = Box(5); print(c.out()); _ = Holder(NC(6)); _ = Holder(7)
    pass(NC(8)).look(); borrow(NC(9)) { $0.look() }; drop(NC(10)); var z = NC(11); swapIn(&z, NC(12)); optional(13); viaP(NC(15)); locks()
}
