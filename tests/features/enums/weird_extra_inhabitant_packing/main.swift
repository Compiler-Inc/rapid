// Spare-bit / extra-inhabitant Optional packing edge cases
enum Unit { case only }
enum Two { case a, b }
enum Three { case a, b, c }
final class Tag { let n: Int; init(_ n: Int) { self.n = n } }

func unwrapNested<T>(_ x: T???) -> String {
    switch x {
    case .none: return "nil0"
    case .some(.none): return "nil1"
    case .some(.some(.none)): return "nil2"
    case .some(.some(.some(let v))): return "val(\(v))"
    }
}

let b1: Bool??? = nil
let b2: Bool??? = .some(nil)
let b3: Bool??? = .some(.some(nil))
let b4: Bool??? = .some(.some(.some(true)))
let b5: Bool??? = .some(.some(.some(false)))
print(unwrapNested(b1), unwrapNested(b2), unwrapNested(b3), unwrapNested(b4), unwrapNested(b5))

let u1: Unit??? = nil
let u2: Unit??? = .some(nil)
let u3: Unit??? = .some(.some(nil))
let u4: Unit??? = .some(.some(.some(.only)))
print(unwrapNested(u1), unwrapNested(u2), unwrapNested(u3), unwrapNested(u4))

let t1: Two?? = nil
let t2: Two?? = .some(nil)
let t3: Two?? = .some(.some(.a))
let t4: Two?? = .some(.some(.b))
print([t1, t2, t3, t4].map { x -> String in
    switch x {
    case .none: return "N"
    case .some(.none): return "SN"
    case .some(.some(.a)): return "A"
    case .some(.some(.b)): return "B"
    }
}.joined(separator: ","))

let r1: Tag?? = nil
let r2: Tag?? = .some(nil)
let r3: Tag?? = .some(.some(Tag(7)))
print([r1, r2, r3].map { x -> String in
    switch x {
    case .none: return "0"
    case .some(.none): return "1"
    case .some(.some(let obj)): return "2:\(obj.n)"
    }
}.joined(separator: ","))

struct MixedOpt {
    var a: Three?
    var b: Bool?
    var c: Tag?
}
let mo = [MixedOpt(a: nil, b: false, c: nil), MixedOpt(a: .c, b: nil, c: Tag(9))]
print(mo.map { "\($0.a.map { "\($0)" } ?? "-")/\($0.b.map { "\($0)" } ?? "-")/\($0.c?.n ?? -1)" }.joined(separator: " "))
