func shifted(_ n: Int) -> Int {
    return applyTwice(n) { $0 * 3 + 1 }
}
