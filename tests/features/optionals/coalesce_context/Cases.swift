public class Base { public init() {} }
public class Mid: Base { public override init() {} }
public class Sub: Mid { public override init() {} }
public class Sub2: Mid { public override init() {} }
public protocol P {}
public struct S: P { public init() {} }
public struct Box<T> { public var v: T; public init(v: T) { self.v = v } }

nonisolated(unsafe) var log: [String] = []
func rec<T>(_ tag: String, _ t: T.Type) { log.append("\(tag)=\(t)") }

extension Optional {
    func pmap<U>(_ tag: String, _ f: (Wrapped) -> U) -> U? {
        rec(tag, U.self)
        return self.map(f)
    }
    func pflat<U>(_ tag: String, _ f: (Wrapped) -> U?) -> U? {
        rec(tag, U.self)
        return self.flatMap(f)
    }
}

func wrapOpt<T>(_ tag: String, _ x: T) -> T? { rec(tag, T.self); return x }
func boxVal<T>(_ tag: String, _ b: Box<T>) -> T? { rec(tag, T.self); return b.v }
func descOpt<T>(_ x: T??) -> String {
    switch x {
    case .none: return "outer-nil"
    case .some(.none): return "inner-nil"
    case .some(.some(_)): return "some"
    }
}

public func runCoalesceContext() -> String {
    log = []
    let subOpt: Sub? = Sub()
    let sub2: Sub2 = Sub2()
    let base: Base = Base()
    let intOpt: Int? = 5
    let dblOpt: Double? = 2.5
    let anyVal: Any = "hi"
    let sOpt: S? = S()
    let pVal: any P = S()
    let arrSub: [Sub] = [Sub()]
    let bSub = Box(v: Sub())
    let val = 2, k = 3

    // Concrete, superclass, common superclass, existential without outer context
    let r0 = intOpt.map { $0 + val + k } ?? 0
    let _ = subOpt.pmap("2a") { $0 } ?? base
    let _ = subOpt.pmap("2b") { let x = $0; return x } ?? base
    let _ = subOpt.pmap("2c") { $0 } ?? sub2
    let _ = intOpt.pmap("2d") { $0 + 1 } ?? anyVal
    let _ = intOpt.pmap("2e") { let x = $0 + 1; return x } ?? anyVal
    let _ = sOpt.pmap("2f") { $0 } ?? pVal
    let _ = sOpt.pmap("2g") { let x = $0; return x } ?? pVal
    let _ = arrSub.first.pmap("2h") { $0 } ?? base
    let _ = [Sub()].first.pmap("2i") { $0 } ?? base

    // With outer contextual type (must not widen plain T when operands already match)
    let _: Base = subOpt.pmap("3a") { $0 } ?? base
    let _: Base = subOpt.pmap("3b") { $0 } ?? sub2
    let _: Base = subOpt.pmap("3c") { $0 } ?? Sub()
    let _: Any = intOpt.pmap("3d") { $0 + 1 } ?? anyVal
    let _: Any = intOpt.pmap("3e") { $0 + 1 } ?? 0
    let _: Any = intOpt.pmap("3f") { let x = $0 + 1; return x } ?? 0
    let _: any P = sOpt.pmap("3g") { $0 } ?? pVal
    let _: any P = sOpt.pmap("3h") { $0 } ?? S()
    let _: Any = intOpt.pmap("3i") { $0 + 1 } ?? "fb"
    let _: Any = intOpt.pmap("3j") { $0 + 1 } ?? 1.5
    let _: Base = subOpt.pmap("3k") { (x: Sub) -> Sub in x } ?? base

    // flatMap ?? fallback
    let _: Base = subOpt.pflat("4a") { $0 } ?? base
    let _: Any = intOpt.pflat("4b") { $0 > 0 ? $0 : nil } ?? anyVal
    let _: Any = intOpt.pflat("4c") { $0 > 0 ? $0 : nil } ?? 0
    let _: Any = intOpt.pflat("4d") { if $0 > 0 { return $0 }; return nil } ?? anyVal

    // Explicit specialization Optional<T>.none / some into nested Optional
    let d1: Int?? = Optional<Int>.none
    let d2: Int?? = Optional.none
    let d3: Base?? = Optional<Sub>.none
    let d4: Base?? = Optional<Sub>.some(Sub())
    log.append("5=\(descOpt(d1)),\(descOpt(d2)),\(descOpt(d3)),\(descOpt(d4))")

    // Optional RHS and contextual Optional
    let optBase: Base? = base
    let _: Base? = subOpt.pmap("6a") { $0 } ?? nil
    let _ = subOpt.pmap("6b") { $0 } ?? optBase
    let _: Base? = subOpt.pmap("6c") { $0 } ?? optBase
    let _: Any? = intOpt.pmap("6d") { $0 + 1 } ?? (anyVal as Any?)
    let _: Base? = subOpt.pmap("6e") { $0 } ?? (Sub() as Sub?)
    let _: Base? = subOpt.pmap("6f") { $0 } ?? Sub()
    let _: Base? = subOpt.pmap("6g") { $0 } ?? sub2
    let _: Any? = intOpt.pmap("6h") { $0 + 1 } ?? nil
    let _: Any? = intOpt.pmap("6i") { $0 + 1 } ?? 0
    let _: Any? = intOpt.pmap("6j") { $0 + 1 } ?? (0 as Int?)

    // Chained maps, wrapOpt, invariant Box, literal fallback under Any
    let _ = subOpt.pmap("A1i") { $0 }.pmap("A1o") { $0 } ?? base
    let _ = intOpt.pmap("A3i") { $0 + 1 }.pmap("A3o") { $0 + 2 } ?? anyVal
    let _ = wrapOpt("B1", Sub()) ?? base
    let _: Base = wrapOpt("B2", Sub()) ?? sub2
    let _: Base = wrapOpt("B3", Sub()) ?? Sub()
    let _ = wrapOpt("B4", 1) ?? anyVal
    let _: Any = wrapOpt("B5", 1) ?? 0
    let _ = boxVal("B6", bSub) ?? base
    let _ = boxVal("B7", bSub) ?? anyVal
    let _: Any = dblOpt.pmap("C1") { $0 + 1.0 } ?? 0
    let _ = dblOpt.pmap("C2") { $0 + 1.0 } ?? 0
    let _: Double = dblOpt.pmap("C3") { $0 + 1.0 } ?? 0
    let sdkC1: Any = dblOpt.map { $0 + 1.0 } ?? 0

    // Function argument, ternary, and double-optional contexts
    func takeBase(_ x: Base) {}
    func takeAny(_ x: Any) {}
    takeBase(subOpt.pmap("D1") { $0 } ?? base)
    takeBase(subOpt.pmap("D2") { $0 } ?? sub2)
    takeAny(intOpt.pmap("D3") { $0 + 1 } ?? anyVal)
    takeAny(intOpt.pmap("D4") { $0 + 1 } ?? 0)
    let _ = true ? (subOpt.pmap("D5") { $0 } ?? base) : base
    let _: Base = true ? (subOpt.pmap("D6") { $0 } ?? Sub()) : base
    let dblSubOpt: Sub?? = Sub()
    let _: Sub? = dblSubOpt.pmap("E1") { $0 } ?? nil
    let _: Base? = dblSubOpt.pmap("E2") { $0 } ?? base

    log.append("r0=\(r0),sdkC1=\(sdkC1 is Double)")
    return log.joined(separator: "\n")
}
