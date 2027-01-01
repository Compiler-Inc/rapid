import Foundation
class Base {}; class Sub: Base { nonisolated(unsafe) static let s = Sub() }; class Other: Base {}
protocol P {}; struct S1: P {}; struct S2: P {}
struct R { let x: Int; let s: Sub; let i: S1; let o: Int? }
nonisolated(unsafe) var log: [String] = []; func say<T>(_ n: String, _ t: T.Type) { log.append("\(n) \(t)") }
func m<T>(_ n: String, _ f: () -> T) -> [T] { say(n, T.self); return [f()] }
func arr<T>(_ n: String, _ t: T) -> [T] { say(n, T.self); return [t] }
func arr2<T>(_ n: String, _ t: [T]) -> [T] { say(n, T.self); return t }
func opt<T>(_ n: String, _ t: T) -> T? { say(n, T.self); return t }
func optf<T>(_ n: String, _ t: () -> T) -> T? { say(n, T.self); return t() }
func optf2<T>(_ n: String, _ t: () -> T?) -> T? { say(n, T.self); return t() }
func pl<T>(_ n: String, _ t: () -> T) -> T { say(n, T.self); return t() }
func kp<T>(_ n: String, _ f: (R) -> T) -> [T] { say(n, T.self); return [f(R(x: 1, s: Sub(), i: S1(), o: 2))] }
func seq<Q: Sequence>(_ n: String, _ q: Q) -> [Q.Element] { say(n, Q.self); return Array(q) }
func dic<T>(_ n: String, _ t: () -> T) -> [String: T] { say(n, T.self); return ["a": t()] }
func tup<T>(_ n: String, _ t: () -> T) -> (T, Int) { say(n, T.self); return (t(), 1) }
func fn<T>(_ n: String, _ t: @escaping () -> T) -> () -> T { say(n, T.self); return t }
func co<T>(_ n: String, _ a: T?, _ b: @autoclosure () -> T) -> T { say(n, T.self); return a ?? b() }
func two<T>(_ n: String, _ a: T, _ b: T) -> T { say(n, T.self); return a }
func twoa<T>(_ n: String, _ a: T, _ b: T) -> [T] { say(n, T.self); return [a] }
func geti() -> Int { 1 }
func gets() -> Sub { Sub() }
func takeAny(_ a: [Any]) {}; func takeAnyO(_ a: [Any]?) {}; func takeBase(_ a: [Base]) {}; func takeP(_ a: [any P]) {}
struct Holder { var a: [Any]?; var b: [Any] = [] }
func all() { var h = Holder(); var ho: Holder? = Holder(); let one = 1, strs: String? = nil, r = R(x: 1, s: Sub(), i: S1(), o: 2)
let a1: [Any] = m("m closure") { one }; let a2: [Any]? = m("m closure opt") { one }
let a3: [Any] = m("m func", geti)
let a4: [Any] = kp("kp", \.x); let a5: [Any]? = kp("kp opt", \.x); h.a = kp("kp assign", \.x); ho?.a = kp("kp chain", \.x); h.b = kp("kp b", \.s)
let a6: [Any] = kp("kp closure") { $0.s }; let a6b: [Any] = kp("kp closure 2st") { let q = $0; return q.s }
let a7: [Any] = arr("arr", one); let a8: [Any] = arr2("arr2 lit", [one]); let xs = [one]; let a9: [Any] = arr2("arr2 var", xs)
let b1: [Base] = m("base closure") { Sub() }; let b2: [Base] = m("base func", gets); let b3: [Base] = kp("base kp", \.s); takeBase(kp("base kp arg", \.s)); takeBase(kp("base cl arg") { $0.s })
let p1: [any P] = m("p closure") { S1() }; let p2: [any P] = kp("p kp", \.i); takeP(kp("p kp arg", \.i)); takeAnyO(kp("any kp arg", \.i))
let c1: [Any] = seq("seq", [one]); let c3: [Base] = seq("seq dv", ["a": Sub()].values)
let d1: [String: Any] = dic("dic") { one }; let d3: () -> Any = fn("fn") { one }
let o1: Any? = optf("optf") { one }; let o2: Any? = optf2("optf2") { r.o }; let o3: Any = optf("optf any") { one }
let e1: Any = pl("pl") { one }; let e2: any P = pl("pl p") { S1() }; let e3: Base = pl("pl base") { Sub() }; let e4: Any? = pl("pl any?") { one }
let i1: [Int?] = m("int? closure") { one }; let i2: [Int?] = kp("int? kp", \.x); let i3: Int? = pl("int? pl") { one }; let i4: [Int?]? = kp("int?? kp", \.x)
func retA() -> [Any] { kp("ret", \.x) }; _ = retA()
let z1: [Any] = [1, 2].map { $0 }; print(type(of: z1))
for l in log { print(l) }; _ = h; _ = ho }
