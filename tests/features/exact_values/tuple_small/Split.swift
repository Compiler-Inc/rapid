func split(_ n: Int, _ on: Bool) -> (Bool, Bool, Int) {
    return (on, !on, n)
}

func flags(_ n: Int) -> (Bool, Bool) {
    return (n > 0, n > 10)
}
