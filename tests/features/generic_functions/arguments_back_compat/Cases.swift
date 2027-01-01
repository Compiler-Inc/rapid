class Base {
    var name: String { "Base" }
}

class SubA: Base {
    override var name: String { "SubA" }
}

class SubB: Base {
    override var name: String { "SubB" }
}

protocol Tag {
    var label: String { get }
}

struct Alpha: Tag {
    var label: String { "alpha" }
}

struct Beta: Tag {
    var label: String { "beta" }
}

func secondArg<U, T>(_ u: U, _ t: T) -> T { t }
func sameType<T>(_ a: T, _ b: T) -> String { "\(T.self)" }
func takeList<T>(_ xs: [T?]) -> String { "\(T.self):\(xs.count)" }
func takeOne<T>(_ x: T?) -> String { "\(T.self)" }
func pairWithClos<T>(_ x: T, _ make: () -> T) -> (T, Int) { (make(), 1) }

func runCompat() -> [String] {
    let base = Base()
    let subA = SubA()
    let subB = SubB()
    let tag: any Tag = Alpha()
    let beta = Beta()
    let flag = true

    let r1: Base = secondArg(1, subA)
    let r2: Base = secondArg("x", flag ? subA : subB)
    let r3: (Base, Int) = pairWithClos(subA) { flag ? subA : base }
    let r4: (Base, Int) = pairWithClos(subA) { flag ? subA : subB }

    let bs: [Base] = [base]
    let ss: [SubA] = [subA]
    let ts: [any Tag] = [tag]
    let as_: [Alpha] = [Alpha()]
    let db: [String: Base] = ["k": base]
    let ds: [String: SubA] = ["k": subA]

    var value = 42
    let c1 = sameType(bs, ss)
    let c2 = sameType(ss, bs)
    let c3 = sameType(ts, as_)
    let c4 = sameType(as_, ts)
    let c5 = sameType(db, ds)
    let c6 = withUnsafeMutablePointer(to: &value) { mp in
        let rp = UnsafeRawPointer(mp)
        let p = UnsafePointer(mp)
        let mrp = UnsafeMutableRawPointer(mp)
        return "\(sameType(rp, mp))|\(sameType(rp, p))|\(sameType(mrp, mp))"
    }
    let ah: AnyHashable = 7
    let c7 = sameType(ah, 9)

    let e1 = takeList([tag, nil, beta])
    let e2 = takeOne(flag ? tag : nil)
    let e3 = takeOne(flag ? nil : beta)

    return [
        "res=\(r1.name),\(r2.name),\(r3.0.name),\(r4.0.name)",
        "cov=\(c1)|\(c2)|\(c3)|\(c4)|\(c5)",
        "ptr=\(c6)",
        "ah=\(c7)",
        "opt=\(e1)|\(e2)|\(e3)",
    ]
}
