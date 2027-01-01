public protocol P { associatedtype A; func go() -> A }
public struct Row<each T> {}
public struct Wrap<T> {}
public struct Pair<X, Y> { var x: X, y: Y; @inline(never) public init(_ x: X, _ y: Y) { self.x = x; self.y = y } }
@inline(never) public func give<each T>(_ t: repeat each T) -> (repeat each T) { note("give", repeat each t); return (repeat each t) }
@inline(never) public func first<each T>(_ s: String, _ t: repeat each T) -> (repeat each T, String) { (repeat each t, s) }
@inline(never) public func firstOnly<each T>(_ s: String, _ t: repeat each T) -> (String, repeat each T) { (s, repeat each t) }
@inline(never) public func ofTuple<each T>(_ t: (repeat each T)) { note("ofTuple", repeat each t) }
@inline(never) public func take<each T>(_ t: repeat each T) { note("take", repeat each t) }
@inline(never) public func pair<X, Y>(_ x: X, _ y: Y) { note("pair", x, y) }
@inline(never) public func use<T>(_ t: T) -> Bool { note("use", t); return "\(t)" == "stop" }
@inline(never) public func other<T>(_ t: T) -> T { note("other", t); return t is Counted ? Counted((t as! Counted).n + 100) as! T : t }
@inline(never) public func type<T>(_ t: T.Type) { log.append("type \(t)") }
@inline(never) public func check<T>(_ t: T) throws -> T { if "\(t)" == "stop" { throw Stop() }; return t }
struct Stop: Error {}
@inline(never) public func takeTwo<each T, each U>(_ s: String, _ t: repeat each T, n: Int, _ u: repeat each U) { note("two", s, repeat each t); note("and", n, repeat each u) }

// Ours.
@_silgen_name("$s1M3oneyS2iF") func one_(_ n: Int) -> Int
@_silgen_name("$s1M4noneyyF") func none_()
@_silgen_name("$s1M5oneOfySi_SStSi_SStF") func oneOf_(_ n: Int, _ s: String) -> (Int, String)
@_silgen_name("$s1M9onlyFirstyS2SF") func onlyFirst_(_ s: String) -> String
@_silgen_name("$s1M7passOneyySSF") func passOne_(_ s: String)
@_silgen_name("$s1M8passNoneyyF") func passNone_()
@_silgen_name("$s1M4grid_1uyxxQp_q_q_QptRvzRv_r0_lF") func grid_<each T, each U>(_ t: repeat each T, u: repeat each U)
@_silgen_name("$s1M5inner_1uyxxQp_q_q_QptRvzRv_r0_lF") func inner_<each T, each U>(_ t: repeat each T, u: repeat each U)
@_silgen_name("$s1M4sameyyxxQpRvzlF") func same_<each T>(_ t: repeat each T)
@_silgen_name("$s1M5jumps_1nSixxQp_SitRvzlF") func jumps_<each T>(_ t: repeat each T, n: Int) -> Int
@_silgen_name("$s1M7changedyyxxQpRvzlF") func changed_<each T>(_ t: repeat each T)
@_silgen_name("$s1M6bodiesy1AQzxQp_txxQpRvzAA1PRzlF") func bodies_<each T: P>(_ t: repeat each T) -> (repeat (each T).A)
@_silgen_name("$s1M3zip_1uAA4PairVyxq_GxQp_txxQp_q_xQptRvzRv_q_Rhzr0_lF") func zip_<each T, each U>(_ t: repeat each T, u: repeat each U) -> (repeat Pair<each T, each U>)
@_silgen_name("$s1M5typesyyxxQpRvzlF") func types_<each T>(_ t: repeat each T)
@_silgen_name("$s1M4deepyyxxQpRvzlF") func deep_<each T>(_ t: repeat each T)
@_silgen_name("$s1M4bothySS_xxQpSiSStSS_SixxQptKRvzlF") func both_<each T>(_ s: String, _ n: Int, _ t: repeat each T) throws -> (String, repeat each T, Int, String)
@_silgen_name("$s1M6aroundyySS_SixxQptRvzlF") func around_<each T>(_ s: String, _ n: Int, _ t: repeat each T)
@_silgen_name("$s1M4gone_1nSixxQp_SitRvzlF") func gone_<each T>(_ t: repeat each T, n: Int) -> Int

// The same in stock code.
enum Stock {
    static func grid<each T, each U>(_ t: repeat each T, u: repeat each U) { for x in repeat each t { for y in repeat each u { pair(x, y) } } }
    static func inner<each T, each U>(_ t: repeat each T, u: repeat each U) { for x in repeat each t { repeat pair(x, each u) } }
    static func same<each T>(_ t: repeat each T) { for x in repeat each t { repeat pair(x, each t) } }
    static func jumps<each T>(_ t: repeat each T, n: Int) -> Int {
        for x in repeat each t { if use(x) { break }; if use(x) { continue }; pair(x, x) }
        return n
    }
    static func changed<each T>(_ t: repeat each T) {
        var all = (repeat each t)
        for x in repeat each all { all = (repeat other(each t)); pair(x, x) }
        take(repeat each all)
    }
    static func bodies<each T: P>(_ t: repeat each T) -> (repeat (each T).A) { (repeat (each t).go()) }
    static func zip<each T, each U>(_ t: repeat each T, u: repeat each U) -> (repeat Pair<each T, each U>) { (repeat Pair(each t, each u)) }
    static func types<each T>(_ t: repeat each T) { repeat type((Row<repeat each T>, each T).self) }
    static func deep<each T>(_ t: repeat each T) { repeat type((each T, Row<repeat Wrap<each T>>, each T).self) }
    static func both<each T>(_ s: String, _ n: Int, _ t: repeat each T) throws -> (String, repeat each T, Int, String) {
        try (check(s), repeat check(each t), n, check(s))
    }
    static func around<each T>(_ s: String, _ n: Int, _ t: repeat each T) { takeTwo(s, repeat each t, n: n, repeat each t) }
}

struct A: P { var n: Int; func go() -> Counted { note("A", n); return Counted(n) } }
struct B: P { var s: String; func go() -> (Int, String) { note("B", s); return (1, s) } }

@inline(never) func alike(_ what: String, _ stock: () -> Void, _ ours: () -> Void) {
    leaves(what, stock)
    let wanted = log
    log = []
    leaves(what, ours)
    if log != wanted || wanted.isEmpty { fatalError("\(what):\n  ours   \(log)\n  stock  \(wanted)") }
    log = []
}

@main enum Program {
    static func main() {
        let small = Three(a: 1, b: 2, c: 3), long = String(repeating: "long ", count: 6)
        precondition(one_(41) == 41); none_()
        precondition(oneOf_(3, long) == (3, long) && onlyFirst_(long) == long)
        passOne_(long); passNone_()
        expect("one and none", "give Int:41", "give", "ofTuple String:\(long)", "ofTuple")
        alike("grid", { Stock.grid(small, Counted(1), long, u: 7, Counted(2)); Stock.grid(1, 2, u: 0) },
              { grid_(small, Counted(1), long, u: 7, Counted(2)); grid_(1, 2); grid_(u: 1, 2); grid_(1, 2, u: 0) })
        alike("inner", { Stock.inner(small, Counted(1), u: 7, Counted(2), long) }, { inner_(small, Counted(1), u: 7, Counted(2), long) })
        alike("same", { Stock.same(small, Counted(1), long) }, { same_(small, Counted(1), long) })
        alike("jumps", { precondition(Stock.jumps(1, Counted(1), "stop", 3, n: 5) == 5); _ = Stock.jumps(Counted(2), n: 1) },
              { precondition(jumps_(1, Counted(1), "stop", 3, n: 5) == 5); _ = jumps_(Counted(2), n: 1) })
        alike("changed", { Stock.changed(small, Counted(1), long, Counted(2)) }, { changed_(small, Counted(1), long, Counted(2)) })
        alike("bodies", { let r = Stock.bodies(A(n: 1), B(s: long), A(n: 2)); note("got", r.0, r.1.1, r.2) },
              { let r = bodies_(A(n: 1), B(s: long), A(n: 2)); note("got", r.0, r.1.1, r.2) })
        alike("zip", { let r = Stock.zip(small, Counted(1), u: long, Counted(2)); note("got", r.0.x, r.0.y, r.1.x, r.1.y) },
              { let r = zip_(small, Counted(1), u: long, Counted(2)); note("got", r.0.x, r.0.y, r.1.x, r.1.y) })
        alike("types", { Stock.types(1, small, long) }, { types_(1, small, long) })
        alike("deep", { Stock.deep(1, small, long); Stock.deep(0.5) }, { deep_(1, small, long); deep_(0.5) })
        alike("both", {
            let r = try! Stock.both(long, 9, small, Counted(1)); note("got", r.0, r.1, r.2, r.3, r.4)
            for s in ["stop", long] { do { _ = try Stock.both(s, 1, Counted(1), "stop", Counted(2)) } catch { note("thrown") } }
        }, {
            let r = try! both_(long, 9, small, Counted(1)); note("got", r.0, r.1, r.2, r.3, r.4)
            for s in ["stop", long] { do { _ = try both_(s, 1, Counted(1), "stop", Counted(2)) } catch { note("thrown") } }
        })
        alike("around", { Stock.around(long, 1, small, Counted(1)); Stock.around(long, 2) }, { around_(long, 1, small, Counted(1)); around_(long, 2) })
        precondition(gone_(1, Counted(1), n: 3) == 3)
        print("P44 hard: passed")
    }
}
