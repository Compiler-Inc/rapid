func choose<T>(_ first: Bool, _ a: T, _ b: T) -> T {
    if first {
        return a
    }
    return b
}
