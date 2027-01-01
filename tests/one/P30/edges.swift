// The stock side of edges.ir: odd captures, results, errors and boxes.
nonisolated(unsafe) var alive = 0
nonisolated(unsafe) var failures = 0

final class Counted {
    let value: Int64
    init(_ value: Int64) { self.value = value; alive += 1 }
    deinit { alive -= 1 }
}
func check(_ got: @autoclosure () -> Bool, _ what: String) {
    if !got() { failures += 1; print("FAILED:", what) }
}
protocol Shape { func area() -> Int64 }
protocol Holder { associatedtype Item: Shape; var item: Item { get } }
struct Square: Shape { let side: Counted; func area() -> Int64 { side.value * side.value } }
struct Crate: Holder { let pad: Int8; let item: Square }
extension Int: @retroactive Error {}
struct Failure: Error { let object: Counted; let n: Int64 }

@_silgen_name("host_value") public func hostValue(_ o: AnyObject) -> Int64 { (o as! Counted).value }
@_silgen_name("host_add") public func hostAdd(_ a: Int64, _ b: Int64) -> Int64 { a &+ b }
@_silgen_name("host_vector") public func hostVector(_ a: Int8, _ p: UnsafePointer<SIMD2<Double>>, _ b: Int8, _ o: AnyObject) -> Int64 {
    let v = aligned(p)
    return Int64(a) + Int64(v.x + v.y * 10) + Int64(b) * 10_000 + (o as! Counted).value * 1_000_000
}
func aligned(_ p: UnsafePointer<SIMD2<Double>>) -> SIMD2<Double> {
    check(UInt(bitPattern: p) % 16 == 0, "the alignment of a vector")
    return p.pointee
}
@_silgen_name("host_lane") public func hostLane(_ p: UnsafePointer<SIMD2<Double>>) -> Int64 {
    let v = aligned(p)
    return Int64(v.x + v.y * 10)
}
@_silgen_name("host_three") public func hostThree(_ f: (Int64) -> Int64) -> Int64 { f(1) + f(2) + f(3) }
@_silgen_name("host_five") public func hostFive(_ n: Int64, _ o: AnyObject) -> (Int64, Int64, Int64, Int64, AnyObject) {
    (n, n + 1, n + 2, (o as! Counted).value, Counted(n))
}
@_silgen_name("host_typed") public func hostTyped(_ n: Int64, _ o: AnyObject) throws(Int) -> AnyObject {
    if n < 0 { throw Int((o as! Counted).value) }
    return o
}
@_silgen_name("host_item") func hostItem<H: Holder>(_ h: H, _ n: Int64) -> Int64 { h.item.area() * n }
@_silgen_name("host_rethrow") func hostRethrow<T, E: Error>(_ t: T, _ e: E, _ n: Int64) throws(E) -> T {
    if n < 0 { throw e }
    return t
}

@_silgen_name("make_vector") func makeVector(_ v: UnsafePointer<SIMD2<Double>>, _ b: Int8, _ o: AnyObject) -> (Int8) -> Int64
@_silgen_name("make_five") func makeFive(_ o: AnyObject) -> (Int64) -> (Int64, Int64, Int64, Int64, AnyObject)
@_silgen_name("make_typed") func makeTyped(_ o: AnyObject) -> (Int64) throws(Int) -> AnyObject
@_silgen_name("make_rethrow") func makeRethrow<T, E: Error>(_ t: T, _ e: E) -> (Int64) throws(E) -> T
@_silgen_name("make_same") func makeSame<T: AnyObject>(_ t: T) -> (T) -> T
@_silgen_name("run_give_object") func runGiveObject(_ o: AnyObject) -> AnyObject
@_silgen_name("make_item") func makeItem<H: Holder>(_ h: H) -> (Int64) -> Int64
@_silgen_name("make_method") func makeMethod(_ o: AnyObject) -> (Int64) -> Int64
@_silgen_name("run_lent") func runLent(_ f: (Int64, Int64) -> Int64, _ n: Int64) -> Int64
@_silgen_name("make_weak") func makeWeak(_ o: AnyObject?) -> () -> AnyObject?
@_silgen_name("make_lane") func makeLane(_ v: UnsafePointer<SIMD2<Double>>) -> () -> Int64
@_silgen_name("box_address") func boxAddress() -> UnsafeRawPointer
@_silgen_name("make_empty") func makeEmpty() -> (Int64) -> Int64
@_silgen_name("make_take") func makeTake(_ o: AnyObject) -> (__owned AnyObject, inout Int64) -> Void

func generic<T, E: Error>(_ t: T, _ e: E, _ same: (T, T) -> Bool, _ sameError: (E) -> Bool) {
    let f = makeRethrow(t, e)
    for _ in 0..<2 {
        do throws(E) { let got = try f(1); check(same(got, t), "a result of unknown type") } catch { check(false, "nothing to throw") }
        do throws(E) { _ = try f(-1); check(false, "an error of unknown type") } catch { check(sameError(error), "the error") }
    }
}

func round() {
    var lanes = SIMD2<Double>(1, 2)
    let vector = makeVector(&lanes, 5, Counted(6))
    check(vector(7) == 7 + 21 + 50_000 + 6_000_000, "a vector between small captures")
    check(alive == 1, "the object behind a vector")

    let five = makeFive(Counted(9))(3)
    check(five.0 == 3 && five.1 == 4 && five.2 == 5 && five.3 == 9 && (five.4 as! Counted).value == 3, "five results")

    let typed = makeTyped(Counted(12))
    check(((try? typed(1)) as? Counted)?.value == 12, "a typed closure that returns")
    do throws(Int) { _ = try typed(-1); check(false, "a typed error") } catch { check(error == 12, "typed error \(error)") }
    generic(Counted(1), Failure(object: Counted(2), n: 3), { $0 === $1 }, { $0.object.value == 2 && $0.n == 3 })
    generic(Int8(4), 77, { $0 == $1 }, { $0 == 77 })
    generic("a text that is too long for a small string", Failure(object: Counted(5), n: 6), { $0 == $1 }, { $0.n == 6 })

    let object = Counted(20)
    check(makeSame(Counted(21))(object) === object, "an object of unknown class")
    check(runGiveObject(object) === object, "a generic function with known arguments")
    let item = makeItem(Crate(pad: 1, item: Square(side: Counted(4))))
    check(item(2) == 32 && item(3) == 48, "a witness of an associated type")
    let method = makeMethod(Counted(30))
    check(method(1) == 31 && method(2) == 32, "a method with its object")
    check(runLent({ $0 * $1 + object.value }, 10) == 60 + 60, "a closure of a lent closure")

    var held: Counted? = Counted(40)
    let weak = makeWeak(held)
    check((weak() as? Counted)?.value == 40, "a weak variable")
    held = nil
    check(weak() == nil, "a weak variable whose object is gone")
    check(makeWeak(nil)() == nil, "a weak variable without object")
    check(makeLane(&lanes)() == 21, "a vector in a box")
    check(UInt(bitPattern: boxAddress()) % 16 == 0, "the alignment of a box")
    check(makeEmpty()(8) == 8, "nothing in the capture")

    var sum: Int64 = 1
    let take = makeTake(Counted(100))
    take(Counted(10), &sum)
    take(object, &sum)
    check(sum == 1 + 110 + 120, "taken and changed arguments")
}

for _ in 0..<500 { round() }
check(alive == 0, "\(alive) objects are left")
print(failures == 0 ? "P30 edges: passed" : "P30 edges: \(failures) failed")
if failures != 0 { fatalError() }
