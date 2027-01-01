enum BoxErr: Error { case boom }

func withOpt<T>(_ value: T?, _ handler: (T) throws -> Void = { _ in }) rethrows -> Bool {
    guard let v = value else { return false }
    try handler(v)
    return true
}

func checkDefaults() -> String {
    let a = (try? withOpt(Optional(7))) ?? false
    let b = (try? withOpt(Int?.none)) ?? true
    var seen = 0
    let c = withOpt(Optional(9)) { seen = $0 }
    var threw = false
    do {
        _ = try withOpt(Optional(3)) { _ in throw BoxErr.boom }
    } catch {
        threw = true
    }
    return "\(a) \(b) \(c) \(seen) \(threw)"
}
