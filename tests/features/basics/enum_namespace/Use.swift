func trimmed(_ a: Int, _ b: Int) -> Int {
    return Limits.clamp(a) - Limits.clamp(b)
}
