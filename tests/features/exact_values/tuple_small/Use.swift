func total(_ n: Int) -> Int {
    let parts = split(n, n > 5)
    if parts.0 { return parts.2 * 2 }
    if parts.1 { return parts.2 * 3 }
    return 0
}
