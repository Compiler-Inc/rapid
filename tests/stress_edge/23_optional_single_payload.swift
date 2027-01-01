struct Tiny { var v: Int32; var b: Bool }
final class Box { var n: Int; init(_ n: Int) { self.n = n } }
enum Color { case red, green, blue }

var sideEffects = 0
@inline(never) func fallback() -> Int {
    sideEffects += 1
    return 77
}

let ot1: Tiny? = Tiny(v: 12, b: true)
let ot2: Tiny? = nil
let ob1: Box? = Box(9)
let ob2: Box? = nil
let oc1: Color? = .green
let oc2: Color? = nil

print("tiny:\(ot1?.v ?? -1),\(ot2?.v ?? -1)")
print("box:\(ob1?.n ?? -1),\(ob2?.n ?? -1)")
print("col:\(oc1 == .green),\(oc2 == nil)")

// Double optional
let oo0: Int?? = .none
let oo1: Int?? = .some(.none)
let oo2: Int?? = .some(.some(42))

func fmt(_ x: Int??) -> String {
    switch x {
    case .none: return "none"
    case .some(.none): return "some_none"
    case .some(.some(let v)): return "some(\(v))"
    }
}
print("oo:\(fmt(oo0)),\(fmt(oo1)),\(fmt(oo2))")

// Short-circuiting ??
let a: Int? = 5
let b: Int? = nil
let r1 = a ?? fallback()
let r2 = b ?? fallback()
print("sc:\(r1),\(r2),\(sideEffects)")
