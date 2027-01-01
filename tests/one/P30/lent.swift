// The stock side of lent.ir: closures in the frame of our code, and methods of a protocol as closures.
nonisolated(unsafe) var alive = 0
nonisolated(unsafe) var failures = 0

final class Counted {
    let value: Int
    init(_ value: Int) { self.value = value; alive += 1 }
    deinit { alive -= 1 }
}
actor Place {
    init() { alive += 1 }
    deinit { alive -= 1 }
}
func check(_ got: @autoclosure () -> Bool, _ what: String) {
    if !got() { failures += 1; print("FAILED:", what) }
}
protocol Shape { func area(_ by: Int) -> Int }
struct Square: Shape { let side: Counted; let pad: Int8; func area(_ by: Int) -> Int { side.value * side.value * by + Int(pad) } }
struct Wide: Shape { let a, b, c, d: Counted; func area(_ by: Int) -> Int { (a.value + b.value + c.value + d.value) * by } }

nonisolated(unsafe) var seen: (any Actor)?
nonisolated(unsafe) var log: [String] = []
@_silgen_name("host_isolation") public func hostIsolation(_ f: @isolated(any) () -> Int) -> Int64 { seen = f.isolation; return 5 }
@_silgen_name("host_lent") public func hostLent(_ f: (Int) -> Int) -> Int { f(1) + f(2) }
@_silgen_name("host_mixed") public func hostMixed<T>(_ t: T, _ a: Int8, _ o: AnyObject, _ n: Int) -> Int {
    log.append("\(t)")
    return Int(a) + (o as! Counted).value * n
}
@_silgen_name("host_kind") func hostKind(_ s: any Shape, _ t: AnyObject.Type, _ n: Int) -> Int { s.area(n) + (t == Counted.self ? 1000 : 0) }

@_silgen_name("lend_isolated") func lendIsolated(_ actor: (any Actor)?, _ kept: AnyObject, _ n: Int) -> Int64
@_silgen_name("lend_mixed") func lendMixed<T>(_ t: T, _ a: Int8, _ o: AnyObject, _ p: AnyObject) -> Int
@_silgen_name("make_area") func makeArea<T: Shape>(_ t: T) -> (Int) -> Int
@_silgen_name("lend_area") func lendArea<T: Shape>(_ t: T) -> Int
@_silgen_name("make_kind") func makeKind(_ s: any Shape, _ t: AnyObject.Type) -> (Int) -> Int

func round() {
    let object = Counted(3), place = Place()
    check(lendIsolated(place, object, 4) == 5 && seen === place, "the isolation of a lent closure")
    check(lendIsolated(nil, object, 4) == 5 && seen == nil, "no isolation")

    log = []
    check(lendMixed("a text that is too long for a small string", -2, object, Counted(10)) == -4 + 30, "two closures on the stack")
    check(log.count == 4 && Set(log).count == 1, "the generic capture: \(log)")
    check(lendMixed((Int8(1), 2.5), 1, object, object) == 2 + 9 && log.last == "(1, 2.5)", "a tuple as capture")

    let area = makeArea(Square(side: Counted(5), pad: 7))
    check(area(1) == 32 && area(2) == 57, "a method of a protocol")
    check(lendArea(Square(side: Counted(5), pad: 7)) == 32 + 57, "a method on the stack")
    let wide = Wide(a: Counted(1), b: Counted(2), c: Counted(3), d: Counted(4))
    check(makeArea(wide)(3) == 30 && lendArea(wide) == 30, "a method of a value that is large")
    check(makeKind(wide, Counted.self)(2) == 1020 && makeKind(Square(side: object, pad: 1), Place.self)(1) == 10, "existential and metatype")
}

for _ in 0..<500 { round() }
seen = nil
check(alive == 0, "\(alive) objects are left")
print(failures == 0 ? "P30 lent: passed" : "P30 lent: \(failures) failed")
if failures != 0 { fatalError() }
