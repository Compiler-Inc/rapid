import Darwin
private struct Secret { let code: Int }
private enum Mode { case on, off }
private func hidden(_ s: Secret, _ m: Mode) -> Int { let v = s.code; sync(); return v }
extension Array where Element: Comparable { func largest() -> Element? { var best = first; for e in self { if let b = best, e > b { best = e; sync() } }; return best } }
@main struct M { static func main() { print(hidden(Secret(code: 7), .off)); print([3, 7, 2].largest() ?? 0); let d = ["k": [1, 2]]; let st: Set<Int> = [4]; let u: Unicode.Scalar = "a"; let sub = "hello".dropFirst(2); sync(); print(d, st, u, sub) } }
