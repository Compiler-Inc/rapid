import Foundation

protocol Goes { func go() -> Int }
struct A: Goes { var n: Int; func go() -> Int { n } }
struct B: Goes { var s: String; func go() -> Int { s.count } }
final class Counted: Goes {
    nonisolated(unsafe) static var alive = 0
    let n: Int
    init(_ n: Int) { self.n = n; Counted.alive += 1 }
    deinit { Counted.alive -= 1 }
    func go() -> Int { n * 100 }
}
protocol Named { associatedtype Name; var name: Name { get } }
struct Cat: Named { var name: String }
struct Dog: Named { var name: Int }
func callAll<R>(_ all: [() -> R]) -> [R] { var a: [R] = []; for f in all { a.append(f()) }; return a }
