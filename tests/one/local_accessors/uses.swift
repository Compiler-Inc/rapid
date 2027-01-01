// ---- readOnly
func readOnly(_ a: Int) -> Int { var v: Int { a + 1 }; return v * v }
// ---- readOnlyNothing
func readOnlyNothing() -> String { var v: String { "con" + "stant" }; return v + v }
// ---- readOnlyGet
func readOnlyGet(_ s: String) -> String { var v: String { get { s + "!" } }; return v + v }
// ---- getSet
func getSet(_ a: Int) -> [Int] {
    var s = a
    var v: Int { get { s * 2 } set { s = newValue + a } }
    let before = v
    v = 5
    let after = v
    v += 1
    return [before, after, v, s]
}
// ---- getSetNamed
func getSetNamed(_ a: Int) -> [Int] {
    var s = a
    var v: Int { get { s } set(given) { s = given * 10 } }
    v = 3
    return [s, v]
}
// ---- passedInout
func passedInout(_ a: Int) -> [Int] {
    var log: [Int] = []
    var s = a
    var v: Int { get { log.append(s); return s } set { log.append(-newValue); s = newValue } }
    add(&v, 7)
    add(&v, 1)
    return log + [s]
}
// ---- capturesInout
func capturesInoutIn(_ a: inout Int) -> Int {
    var v: Int { get { a + 1 } set { a = newValue } }
    v = 4
    add(&v, 2)
    return v
}
func capturesInout(_ a: Int) -> [Int] { var x = a; let r = capturesInoutIn(&x); return [x, r] }
// ---- capturesObject
func capturesObject(_ n: Int) -> [Int] {
    var o = Obj(n)
    var v: Obj { get { o } set { o = newValue } }
    let first = v
    v = Obj(n + 1)
    let old = swapIn(&v, n + 2)
    return [first.n, old, v.n, o.n, live]
}
// ---- partsOfComputed
func partsOfComputed(_ n: Int) -> [Int] {
    var p = Pair(a: n, b: Obj(n))
    var v: Pair { get { p } set { p = newValue } }
    v.a += 3
    v.b = Obj(n * 2)
    add(&v.a, 1)
    return [v.a, v.b.n, p.a, p.b.n]
}
// ---- bigStruct
func bigStruct(_ n: Int) -> [Int] {
    var b = Big(o: Obj(n))
    var v: Big { get { b } set { b = newValue } }
    v.c = 30
    v.o = Obj(n + 1)
    let w = v
    return [w.a + w.b + w.c + w.d + w.e, w.o.n]
}
// ---- elementsOfComputed
func elementsOfComputed(_ n: Int) -> [Int] {
    var a = [n, n + 1, n + 2]
    var v: [Int] { get { a } set { a = newValue } }
    v[1] = 50
    v.append(9)
    v[0] += 1
    return v
}
// ---- optionalComputed
func optionalComputed(_ n: Int) -> [Int] {
    var o: Pair? = Pair(a: n, b: Obj(n))
    var v: Pair? { get { o } set { o = newValue } }
    v?.a = 8
    v!.a += 1
    let r = v?.a ?? -1
    v = nil
    v?.a = 9
    return [r, v?.a ?? 0]
}
// ---- throwingGetter
func throwingGetter(_ a: Int) -> String {
    let o = Obj(a)
    var v: Int { get throws { try check(o.n) + 1 } }
    do { return try "got \(v + v)" } catch { return "\(error)" }
}
// ---- throwingTyped
func throwingTyped(_ a: Int) -> String {
    var v: Int { get throws(Failed) { if a > 5 { throw .with(a) }; return a } }
    do { return "got \(try v)" } catch { switch error { case .with(let n): return "failed \(n)" } }
}
// ---- asyncGetter
func asyncGetter(_ a: Int) async -> Int {
    let o = Obj(a)
    var v: Int { get async { await later(o.n) + 1 } }
    let x = await v
    return await x + v
}
// ---- asyncThrowingGetter
func asyncThrowingGetter(_ a: Int) async -> String {
    let o = Obj(a)
    var v: Obj { get async throws { Obj(try check(await later(o.n))) } }
    do { return try await "got \(v.n)" } catch { return "\(error)" }
}
// ---- builder
func builder(_ n: Int) -> [String] {
    @Lines var v: [String] { n; "v"; if n > 1 { "many" } }
    return v + v
}
// ---- builderCaptures
func builderCaptures(_ n: Int) -> [String] {
    var o = Obj(n), k = n
    @Lines var v: [String] { o; for i in 0..<k { i } }
    let first = v
    o = Obj(n + 5)
    k += 1
    return first + v
}
// ---- builderInBuilder
@Lines func builderInBuilder(_ n: Int) -> [String] {
    let k = n + 1
    @Lines var inner: [String] { k; "inner" }
    var text: String { "text \(k)" }
    text
    inner.joined(separator: "+")
}
// ---- calledByFunctions
func calledByFunctions(_ a: Int) -> [Int] {
    var s = a
    var v: Int { get { s + 1 } set { s = newValue } }
    func twice() -> Int { v * 2 }
    func bump() { v += 1; v = twice() }
    bump()
    return [twice(), s]
}
// ---- callsFunctions
func callsFunctions(_ a: Int) -> [Int] {
    var s = a
    func half() -> Int { s / 2 }
    func put(_ n: Int) { s = n }
    var v: Int { get { half() + later() } set { put(newValue * 2) } }
    func later() -> Int { s > 100 ? 1000 : 0 }
    let first = v
    v = 70
    return [first, v, s]
}
// ---- computedOfComputed
func computedOfComputed(_ a: Int) -> [Int] {
    var s = a
    var v: Int { get { s } set { s = newValue } }
    var w: Int { get { v * 10 } set { v = newValue / 10 } }
    var u: String { "\(w)\(v)" }
    w += 20
    return [s, v, w, u.count]
}
// ---- recursive
func recursive(_ a: Int) -> [Int] {
    var n = a
    var total: Int { if n == 0 { return 0 }; let k = n; n -= 1; return k + total }
    let t = total
    return [t, n]
}
// ---- setterInGetter
func setterInGetter(_ a: Int) -> [Int] {
    var s = a
    var v: Int { get { if s > 3 { v = 1 }; return s } set { s = newValue } }
    let first = v
    return [first, s]
}
// ---- escapingClosure
func escapingClosureMake(_ n: Int) -> (() -> Int, (Int) -> Void) {
    var o = Obj(n)
    var v: Int { get { o.n } set { o = Obj(newValue) } }
    return ({ v + 1 }, { v = $0; v += 1 })
}
func escapingClosure(_ n: Int) -> [Int] {
    let (get, set) = escapingClosureMake(n)
    let before = get()
    set(40)
    return [before, get()]
}
// ---- closureOnStack
func closureOnStack(_ n: Int) -> [Int] {
    var s = n
    var v: Int { get { s } set { s = newValue } }
    let r = run { v += 1; return v }
    return [r, v] + [1, 2].map { $0 * v }
}
// ---- generic
func genericIn<T>(_ t: T, _ u: T) -> [T] {
    var held = t
    var all: [T] { [held, u] }
    var v: T { get { held } set { held = newValue } }
    let a = v
    v = u
    return all + [a, v]
}
func generic(_ n: Int) -> String { "\(genericIn(n, 2)) \(genericIn("a", "b")) \(genericIn(Obj(n), Obj(4)).map { $0.n })" }
// ---- genericProtocol
func genericProtocolIn<T: Hashable & CustomStringConvertible>(_ t: T) -> String {
    var s: Set<T> = []
    var text: String { "\(t.description) \(s.count)" }
    func put() { s.insert(t) }
    let a = text
    put()
    return a + text
}
func genericProtocol(_ n: Int) -> String { genericProtocolIn(n) + genericProtocolIn("x") }
// ---- genericInner
func genericInner<T>(_ t: T) -> [String] {
    var v: T { t }
    func pair<U>(_ u: U) -> String { "\(v) \(u)" }
    return [pair(1), pair("s")]
}
// ---- genericFunctionValue
func genericFunctionValueIn<T>(_ t: T, _ f: @escaping (T) -> T) -> T {
    var held = f
    var g: (T) -> T { get { held } set { held = newValue } }
    g = { [f] in f(f($0)) }
    return g(t)
}
func genericFunctionValue(_ n: Int) -> Int { genericFunctionValueIn(n) { $0 * 3 } }
// ---- functionValue
func functionValue(_ n: Int) -> [Int] {
    let o = Obj(n)
    var f: (Int) -> Int { { $0 + o.n } }
    let g = f
    return [f(1), g(2)]
}
// ---- inMethods
struct Counter {
    var n: Int
    func read() -> Int { var v: Int { n * 2 }; return v + self.n }
    mutating func change() -> Int {
        var v: Int { get { n } set { n = newValue } }
        v += 5
        return v
    }
    static func make(_ n: Int) -> Int { var c: Self { Self(n: n) }; return c.n }
}
final class Holder {
    var o: Obj
    init(_ n: Int) { o = Obj(n) }
    func change() -> [Int] {
        var v: Obj { get { o } set { self.o = newValue } }
        let before = v.n
        v = Obj(before + 1)
        return [before, v.n]
    }
    var twice: Int { var v: Int { o.n }; return v + v }
}
func inMethods(_ n: Int) -> [Int] {
    var c = Counter(n: n)
    let h = Holder(n)
    return [c.read(), c.change(), c.n, Counter.make(n)] + h.change() + [h.twice]
}
// ---- inInit
struct Made {
    let a: Int, b: Int
    init(_ n: Int) {
        var v: Int { n + 1 }
        a = v
        b = v * 2
    }
}
func inInit(_ n: Int) -> [Int] { let m = Made(n); return [m.a, m.b] }
// ---- constantSetLater
func constantSetLater(_ n: Int) -> [Int] {
    let e: Int
    let o: Obj
    if n > 1 { e = n } else { e = 0 }
    o = Obj(e)
    var v: Int { e + o.n }
    return [v]
}
// ---- inBranches
func inBranches(_ n: Int) -> [Int] {
    var out: [Int] = []
    for i in 0..<n {
        var v: Int { i * n }
        if i % 2 == 0 { var v: Int { -i }; out.append(v) } else { out.append(v) }
    }
    return out
}
// ---- sameNames
func sameNames(_ n: Int) -> [String] {
    var out: [String] = []
    do { var v: Int { n }; out.append("\(v)") }
    do { var v: String { "s\(n)" }; out.append(v) }
    let f = { () -> Int in var v: Int { n * 3 }; return v }
    out.append("\(f())")
    return out
}
// ---- nestedFunctions
func nestedFunctions(_ n: Int) -> Int {
    var v: Int {
        func deep(_ k: Int) -> Int { var w: Int { k + n }; return w }
        let f = { deep($0) + 1 }
        return f(1) + deep(2)
    }
    return v
}
// ---- tupleComputed
func tupleComputed(_ n: Int) -> [Int] {
    var a = n, o = Obj(n)
    var v: (Int, o: Obj) { get { (a, o) } set { (a, o) = newValue } }
    v.0 = 6
    v.o = Obj(7)
    let (x, y) = v
    v = (1, Obj(2))
    return [x, y.n, a, o.n]
}
// ---- existentialComputed
func existentialComputed(_ n: Int) -> String {
    var x: Any = n
    var v: Any { get { x } set { x = newValue } }
    let a = "\(v)"
    v = "text"
    return a + "\(v)"
}
// ---- modifyCoroutine
func modifyCoroutine(_ n: Int) -> [Int] {
    var a = [n, n]
    var v: [Int] { _read { yield a } _modify { yield &a } }
    v.append(3)
    v[0] = 8
    return v
}
// ---- didSetOnly
func didSetOnly(_ n: Int) -> [Int] {
    var log: [Int] = []
    var x = n { didSet { log.append(x) } }
    x = 5
    x += 1
    add(&x, 10)
    return log + [x]
}
// ---- didSetOld
func didSetOld(_ n: Int) -> [Int] {
    var log: [Int] = []
    var x = n { didSet { log.append(oldValue * 100 + x) } }
    x = 5
    add(&x, 1)
    return log
}
// ---- willSetDidSet
func willSetDidSet(_ n: Int) -> [Int] {
    var log: [Int] = []
    var x: Int = say("first", n) { willSet { log.append(newValue - x) } didSet { log.append(x - oldValue) } }
    x = say("second", 50)
    x += 1
    return log + [x]
}
// ---- observersNamed
func observersNamed(_ n: Int) -> [Int] {
    var log: [Int] = []
    var x = n { willSet(next) { log.append(next) } didSet(last) { log.append(last) } }
    x = 7
    return log + [x]
}
// ---- observedObject
func observedObject(_ n: Int) -> [Int] {
    var log: [Int] = []
    var x = Obj(n) { willSet { log.append(newValue.n) } didSet { log.append(oldValue.n) } }
    x = Obj(n + 1)
    log.append(swapIn(&x, n + 2))
    return log + [x.n, live]
}
// ---- observedStruct
func observedStruct(_ n: Int) -> [Int] {
    var log: [Int] = []
    var p = Pair(a: n, b: Obj(n)) { didSet { log.append(oldValue.a); log.append(p.b.n) } }
    p.a = 9
    p.b = Obj(n + 1)
    add(&p.a, 1)
    return log + [p.a]
}
// ---- observedArray
func observedArray(_ n: Int) -> [Int] {
    var changes = 0
    var a = [n] { didSet { changes += a.count } }
    a.append(1)
    a[0] = 2
    a += [3]
    return a + [changes]
}
// ---- observedOptional
func observedOptional(_ n: Int) -> [Int] {
    var log: [Int] = []
    var o: Obj? { didSet { log.append(oldValue?.n ?? -1) } }
    o = Obj(n)
    o = nil
    o = Obj(n + 1)
    return log + [o!.n]
}
// ---- observedInClosures
func observedInClosuresMake(_ n: Int) -> () -> [Int] {
    var log: [Int] = []
    var x = n { didSet { log.append(x - oldValue) } }
    func set(_ k: Int) { x = k }
    set(n + 2)
    return { x *= 2; set(x + 1); return log + [x] }
}
func observedInClosures(_ n: Int) -> [Int] { let f = observedInClosuresMake(n); return f() + f() }
// ---- observerSetsItself
func observerSetsItself(_ n: Int) -> [Int] {
    var count = 0
    var x = n { didSet { count += 1; if x > 10 { x = 10 } } }
    x = 99
    return [x, count]
}
// ---- observedGeneric
func observedGenericIn<T>(_ a: T, _ b: T) -> String {
    var log = ""
    var x = a { willSet { log += "\(newValue)," } didSet { log += "\(oldValue)," } }
    var held = a
    x = b
    swap(&x, &held)
    return log + "\(x)"
}
func observedGeneric(_ n: Int) -> String { observedGenericIn(n, 2) + observedGenericIn("a", "b") }
// ---- observedWeak
func observedWeak(_ n: Int) -> [Int] {
    var log: [Int] = []
    let a = Obj(n), b = Obj(n + 1)
    weak var w = a { didSet { log.append(oldValue?.n ?? -1); log.append(w?.n ?? -1) } }
    w = b
    w = nil
    withExtendedLifetime((a, b)) {}
    return log
}
// ---- lazyValue
func lazyValue(_ n: Int) -> [Int] {
    lazy var x = say("made", n)
    print("  before")
    let a = x
    let b = x
    x = 5
    x += 1
    return [a, b, x]
}
// ---- lazyTyped
func lazyTyped(_ n: Int) -> [Int] {
    var k = n
    lazy var x: Int = k * 2
    k = 10
    let a = x
    k = 20
    return [a, x]
}
// ---- lazyNever
func lazyNever(_ n: Int) -> Int { lazy var x = Obj(say("never", n)); return n > 100 ? x.n : live }
// ---- lazySetFirst
func lazySetFirst(_ n: Int) -> Int { lazy var x = Obj(say("never", n)); x = Obj(3); return x.n }
// ---- lazyObject
func lazyObject(_ n: Int) -> [Int] {
    let o = Obj(n)
    lazy var x = Obj(o.n + 1)
    let a = x.n
    let old = swapIn(&x, 8)
    return [a, old, x.n]
}
// ---- lazyOptional
func lazyOptional(_ n: Int) -> [Int] {
    lazy var x: Int? = { print("  asked"); return n > 50 ? n : nil }()
    return [x ?? -1, x ?? -2]
}
// ---- lazyInClosures
func lazyInClosures(_ n: Int) -> [Int] {
    lazy var x = say("made", n)
    func read() -> Int { x + 1 }
    let f = { x += 1; return x }
    return [read(), f(), read()]
}
// ---- lazyGeneric
func lazyGenericIn<T>(_ t: T) -> [T] { lazy var x = [t, t]; x.append(t); return x }
func lazyGeneric(_ n: Int) -> String { "\(lazyGenericIn(n))\(lazyGenericIn("s"))" }
