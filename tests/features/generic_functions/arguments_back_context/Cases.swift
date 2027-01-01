// Bidirectional generic type argument inference: optional promotion, settled arguments,
// firm receivers with unrelated own params, tuple-label/effect conversions, existential
// collections/defaults, and untyped throwing contexts.

class Base {
    var tag: String { "Base" }
}

class Mid: Base {
    override var tag: String { "Mid" }
}

class Sub1: Mid {
    override var tag: String { "Sub1" }
}

class Sub2: Mid {
    override var tag: String { "Sub2" }
}

protocol Item {
    var label: String { get }
}

struct Alpha: Item {
    var label: String { "alpha" }
}

struct Beta: Item {
    var label: String { "beta" }
}

struct Box<T> {
    var value: T
}

nonisolated(unsafe) var records: [String] = []

func logType<T>(_ name: String, _ t: T.Type) {
    records.append("\(name)=\(t)")
}

func pickOpt<T>(_ a: T?, _ b: T) -> T {
    logType("pickOpt", T.self)
    return a ?? b
}

func pickCl<T>(_ a: T, _ b: () -> T) -> T {
    logType("pickCl", T.self)
    return a
}

func withBox<T>(_ a: T, _ b: Box<T>) -> T {
    logType("withBox", T.self)
    return a
}

func withMeta<T>(_ a: T, _ t: T.Type) -> T {
    logType("withMeta", T.self)
    return a
}

func withArr<T>(_ a: T, _ xs: [T]) -> T {
    logType("withArr", T.self)
    return a
}

func makePairWithMeta<T>(_ t: T.Type, _ f: () -> T) -> (T, Int) {
    logType("pairMeta", T.self)
    return (f(), 1)
}

func makeOptPair<T, U>(_ a: T, _ b: U) -> (T, U)? {
    logType("optPair", (T, U).self)
    return (a, b)
}

func makeFn<T>(_ x: T) -> () -> T {
    logType("makeFn", T.self)
    return { x }
}

func takeArr<T>(_ xs: [T]) -> Int {
    logType("takeArr", T.self)
    return xs.count
}

func takeDict<K: Hashable, V>(_ d: [K: V]) -> Int {
    logType("takeDict", V.self)
    return d.count
}

func takeVal<T>(_ x: T) -> String {
    logType("takeVal", T.self)
    return "\(T.self)"
}

func defExist<T>(_ x: T = Alpha() as any Item) -> String {
    logType("defExist", T.self)
    return "\(T.self)"
}

func runThrowing<E: Error>(_ body: () throws(E) -> Int) throws(E) -> Int {
    logType("runThrowing", E.self)
    return try body()
}

func runAll() throws -> [String] {
    records = []
    let b = Base()
    let s1 = Sub1()
    let s2 = Sub2()
    let p1: any Item = Alpha()

    let r1: Base = pickOpt(b, s1)
    let r2: Base = pickOpt(s1, b)
    let r3: Base = pickOpt(s1, s2)
    let r4: Base = pickCl(s1) { b }
    let r5: Base = pickCl(s1) { s2 }
    let r6: Base = withBox(s1, Box<Base>(value: b))
    let r7: Base = withMeta(s1, Base.self)
    let r8: Base = withArr(s1, [b])
    let r9: (Base, Int) = makePairWithMeta(Base.self) { Sub1() }

    let subs: [Sub1] = [s1, Sub1()]
    let f1: [Base] = subs.filter { _ in true }
    let f2: Base? = subs.first(where: { _ in true })
    let f3: Base? = subs.dropFirst().first
    let f4: [Base] = [b].compactMap { $0 }

    let pOpt: (a: Int, b: String)? = makeOptPair(1, "hi")
    let fnThrow: () throws -> Int = makeFn(42)
    let n1 = takeArr([p1, Beta()])
    let n2 = takeDict(["a": p1, "b": Beta()])
    let n3 = takeVal(true ? p1 : Beta())
    let n4 = defExist()
    let throwingFn: () throws -> Int = { 7 }
    let n5 = try runThrowing(throwingFn)

    records.append("tags=\(r1.tag),\(r2.tag),\(r3.tag),\(r4.tag),\(r5.tag),\(r6.tag),\(r7.tag),\(r8.tag),\(r9.0.tag)")
    records.append("seq=\(f1.count),\(f2?.tag ?? "nil"),\(f3?.tag ?? "nil"),\(f4.count)")
    records.append("conv=\(pOpt?.a ?? 0),\(pOpt?.b ?? ""),\(try fnThrow())")
    records.append("exist=\(n1),\(n2),\(n3),\(n4),\(n5)")
    return records
}
