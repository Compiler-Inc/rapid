func name(_ e: any Error) -> String {
    switch e {
    case let s as Small: return "small \(s.n)"
    case Named.pair(let a, let b): return "pair \(a) \(b)"
    case is Named: return "named"
    case let s as Shared: return "shared \(s.text)"
    default: return "other"
    }
}
func rethrown<E: Error>(_ e: E) -> String {
    do { throw boxed(e) } catch { return name(error) }
}
