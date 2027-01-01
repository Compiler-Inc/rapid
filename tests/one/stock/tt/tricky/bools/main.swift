func f(_ a: Bool, _ b: Bool, _ c: Bool?) -> Int {
    switch (a, b) {
    case (true, false): return 1
    case (true, true): return 2
    case (false, _): break
    }
    switch c { case true?: return 3; case .some(false): return 4; case nil: return 5 }
}
print(f(true, false, nil), f(false, true, true))
