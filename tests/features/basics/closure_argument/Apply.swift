func applyTwice(_ n: Int, _ change: (Int) -> Int) -> Int {
    return change(change(n))
}
