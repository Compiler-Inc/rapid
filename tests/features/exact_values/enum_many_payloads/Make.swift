func event(_ n: Int) -> Event {
    if n == 0 { return .moved(-12) }
    if n == 1 { return .renamed("a new name that does not fit inline") }
    if n == 2 { return .scaled(1.75) }
    if n == 3 { return .opened }
    if n == 4 { return .closed }
    return .failed
}
