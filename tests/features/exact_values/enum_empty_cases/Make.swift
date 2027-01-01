func number(_ n: Int) -> Number {
    if n == 1 { return .low }
    if n == 2 { return .high }
    if n == 3 { return .lost }
    return .value(n)
}

func real(_ n: Int) -> Real {
    if n == 1 { return .none }
    if n == 2 { return .endless }
    return .value(0.25)
}

func small(_ n: Int) -> Small {
    if n == 1 { return .first }
    if n == 2 { return .second }
    if n == 3 { return .third }
    return .value(-1)
}
