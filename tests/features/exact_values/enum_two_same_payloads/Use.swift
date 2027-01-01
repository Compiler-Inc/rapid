func source(_ n: Int) -> Source {
    if n == 0 { return .local("here") }
    if n == 1 { return .remote("a place far away from this one") }
    return .missing
}

func signal(_ n: Int) -> Signal {
    if n == 0 { return .on(true) }
    if n == 1 { return .off(false) }
    return .idle
}

func amount(_ n: Int) -> Amount {
    if n == 0 { return .coins(-1) }
    return .notes(n)
}
