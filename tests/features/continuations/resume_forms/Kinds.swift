final class Log { var lines: [String] = []; func add(_ s: String) { lines.append(s) } }
struct Big: Sendable { var a: Int, b: Double, c: String, d: [Int], e: Bool, f: UInt8 }
enum Kind: Sendable { case none, one(Int), pair(String, Double) }
func big(_ n: Int) async -> Big {
    await withCheckedContinuation { c in c.resume(returning: Big(a: n, b: Double(n) / 4, c: "s\(n)", d: [n, n], e: n > 2, f: UInt8(n))) }
}
func kind(_ n: Int) async -> Kind {
    await withCheckedContinuation { c in
        switch n { case 0: c.resume(returning: .none); case 1: c.resume(returning: .one(11)); default: c.resume(returning: .pair("z", 1.5)) }
    }
}
func triple() async -> (Int, String, Double) { await withCheckedContinuation { $0.resume(returning: (1, "two", 3.0)) } }
func small() async -> (UInt8, Bool, Float) {
    let a = await withCheckedContinuation { $0.resume(returning: UInt8(200)) }
    let b = await withCheckedContinuation { $0.resume(returning: a > 100) }
    let c = await withCheckedContinuation { $0.resume(returning: Float(a) / 8) }
    return (a, b, c)
}
