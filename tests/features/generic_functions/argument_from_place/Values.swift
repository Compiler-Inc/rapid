func seq<Q: Sequence>(_ q: Q) -> [Q.Element] { print(Q.self); return Array(q) }
func f(_ d: [Int: Sub]) -> [Base] { seq(d.values) }
func g(_ d: [Int: Sub]) -> [Any] { seq(d.values) }
func h(_ d: [Int: Sub]) -> [Any] { Array(d.values) }
func i(_ d: [Int: Sub]) -> [Base]? { Array(d.values) }
func j(_ d: [Int: Sub]) -> [Any] { Array(d.keys) }
func l(_ d: Set<Int>) -> [Any] { d.sorted() }
class Oth: Base {}
nonisolated(unsafe) var seen = ""
func same<T>(_ t: T) -> T { seen += "\(T.self) "; return t }
func make<T>(_ t: () -> T) -> T { seen += "\(T.self) "; return t() }
func pick<T>(_ a: T, _ b: T) -> T { seen += "\(T.self) "; return a }
func pickc<T>(_ a: T?, _ b: () -> T) -> T { seen += "\(T.self) "; return a ?? b() }
func both() -> String {
    let a: Base = same(Sub()); let b: Base = make { Sub() }; let d: Base? = make { Sub() }
    let g: Base = same(a); let h: Base = pickc(nil, { Sub() }); let i: Base? = same(Sub()); let j: Base = make { return Sub() }
    _ = (a, b, d, g, h, i, j); return seen
}
