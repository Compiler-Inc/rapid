nonisolated(unsafe) var live = 0, made = 0

/// Counts its instances, so that one that is never released, or released twice, is seen.
final class Obj {
    let n: Int
    init(_ n: Int) { self.n = n; live += 1; made += 1 }
    deinit { live -= 1 }
}

struct Pair { var a: Int; var b: Obj }
struct Big { var a = 1, b = 2, c = 3, d = 4, e = 5; var o: Obj }
enum Failed: Error { case with(Int) }

@resultBuilder enum Lines {
    static func buildExpression(_ n: Int) -> [String] { ["\(n)"] }
    static func buildExpression(_ s: String) -> [String] { [s] }
    static func buildExpression(_ o: Obj) -> [String] { ["obj \(o.n)"] }
    static func buildBlock(_ parts: [String]...) -> [String] { parts.flatMap { $0 } }
    static func buildOptional(_ part: [String]?) -> [String] { part ?? [] }
    static func buildEither(first: [String]) -> [String] { first }
    static func buildEither(second: [String]) -> [String] { second }
    static func buildArray(_ parts: [[String]]) -> [String] { parts.flatMap { $0 } }
}

func add(_ x: inout Int, _ n: Int) { x += n }
func swapIn(_ x: inout Obj, _ n: Int) -> Int { let old = x.n; x = Obj(n); return old }
func say(_ what: String, _ n: Int) -> Int { print("  \(what) \(n)"); return n }
func check(_ n: Int) throws -> Int { if n > 9 { throw Failed.with(n) }; return n }
func later(_ n: Int) async -> Int { await Task.yield(); return n }
func run(_ f: () -> Int) -> Int { f() + f() }
