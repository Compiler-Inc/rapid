enum Boxes {
class Base { required init() {} }; class Sub: Base {}
struct Bx<T> { var v: T }; struct P { var a = [Sub()]; var i = [1]; func subs() -> [Sub] { a }; func ints() -> [Int] { i } }
static func box<T>(_ n: String, _ a: [T]) -> T { log.append("\(n) \(T.self)"); return a[0] }
static func dic<T>(_ n: String, _ a: [String: T]) -> T { log.append("\(n) \(T.self)"); return a["a"]! }
static func se<T: Hashable>(_ n: String, _ a: Set<T>) -> T { log.append("\(n) \(T.self)"); return a.first! }
static func op<T>(_ n: String, _ a: T?) -> T { log.append("\(n) \(T.self)"); return a! }
static func bx<T>(_ n: String, _ a: Bx<T>) -> T { log.append("\(n) \(T.self)"); return a.v }
static func va<T>(_ n: String, _ a: T...) -> T { log.append("\(n) \(T.self)"); return a[0] }
nonisolated(unsafe) static var log: [String] = []
static func all() {
let s = [Sub()], i = [1], ds = ["a": Sub()], di = ["a": 1], si: Set<Int> = [1], os: Sub? = Sub(), oi: Int? = 1, xs = Bx(v: Sub()), xi = Bx(v: 1), p = P()
let a1: Base = box("arr cls", s); let a2: Int? = box("arr int?", i); let a3: Base? = box("arr cls?", s); let a4: Any = box("arr any", i)
let b1: Base = dic("dic cls", ds); let b2: Int? = dic("dic int?", di); let b3: Base? = dic("dic cls?", ds)
let c2: Int? = se("set int?", si); let d1: Base = op("opt cls", os); let d2: Int? = op("opt int?", oi); let d3: Base? = op("opt cls?", os)
let e1: Base = bx("bx cls", xs); let e2: Int? = bx("bx int?", xi); let e3: Base? = bx("bx cls?", xs)
let f1: Base = box("lit cls", [Sub()]); let f2: Int? = box("lit int?", [1]); let f3: Int? = box("lit var?", [i[0]]); let f4: Base? = box("lit cls?", [Sub()])
let g1: Base = box("mem cls", p.a); let g2: Int? = box("mem int?", p.i); let g3: Base = box("call cls", p.subs()); let g4: Int? = box("call int?", p.ints())
let h1: Base = va("va cls", Sub()); let h2: Int? = va("va int?", i[0]); let h3: Base = va("va cls2", s[0], s[0]); let h4: Int? = va("va lit?", 1)
let j1: Base = op("opt plain", s[0]); let j2: Int? = op("opt plain?", i[0]); let j3: Base = dic("dlit cls", ["a": Sub()]); let j4: Int? = dic("dlit?", ["a": i[0]])
let k1: Int? = box("tern", i.isEmpty ? i : p.i); let k2: Int? = box("paren", (i)); let k3: Int? = box("plus", i + i); let k4: Int? = box("map", i.map { $0 }); let k5: Base = box("map cls", s.map { $0 })
_ = (a1,a2,a3,a4,b1,b2,b3,c2,d1,d2,d3); _ = (e1,e2,e3,f1,f2,f3,f4,g1,g2,g3,g4); _ = (h1,h2,h3,h4,j1,j2,j3,j4,k1,k2,k3,k4,k5); for l in log { print(l) } }

}
