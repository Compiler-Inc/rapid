// Opaque return types + conditional conformances + witness tables
protocol Eval {
    associatedtype Out
    func run() -> Out
}

struct Leaf<T>: Eval {
    let v: T
    func run() -> T { v }
}
struct Pair<A: Eval, B: Eval>: Eval {
    let a: A
    let b: B
    func run() -> (A.Out, B.Out) { (a.run(), b.run()) }
}
extension Leaf: Equatable where T: Equatable {}
extension Pair: Equatable where A: Equatable, B: Equatable {}

func makeOpaque(_ n: Int) -> some Eval & Equatable {
    if n > 0 {
        return Pair(a: Leaf(v: n), b: Leaf(v: n * 3))
    }
    return Pair(a: Leaf(v: 0), b: Leaf(v: -1))
}

func checkEq<T: Equatable>(_ x: T, _ y: T) -> Bool { x == y }

let p1 = makeOpaque(4)
let p2 = makeOpaque(4)
let p3 = makeOpaque(0)
print(p1.run(), p3.run())
print(checkEq(p1, p2), checkEq(p1, p3))

protocol Summarizable {
    func summary() -> String
}
extension Array: Summarizable where Element: Summarizable {
    func summary() -> String { "[" + map { $0.summary() }.joined(separator: ",") + "]" }
}
extension Int: Summarizable {
    func summary() -> String { "\(self)" }
}

func sumIt<T: Summarizable>(_ x: T) -> String { x.summary() }
print(sumIt([[1, 2], [], [3, 4, 5]]))
