func halfOr(_ n: Int, _ other: Int) -> Int {
    if let h = half(n) {
        return h
    }
    return other
}
