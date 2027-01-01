enum K { case on, off(Int), pair(a: Int, b: Bool) }
func t(_ k: K, _ p: (Bool, Bool?)) -> Int {
    switch k { case .on: break; case .off(let n): return n; default: return 9 }
    switch p { case (true, false?): return 1; case (false, true?): return 2; case (_, nil): return 3; case (true, true?): return 4; case (false, false?): return 5 }
}
func u(_ k: K) -> Int { if case .pair(let a, _) = k { return a }; return 0 }
func v() -> Int {
    if #unavailable(iOS 27.1, macOS 14) { return 1 }
    guard #available(iOS 17.4.1, *), 1 < 2 else { return 2 }
    return 3
}
print(t(.on, (true, false)), u(.pair(a: 1, b: true)), v())
