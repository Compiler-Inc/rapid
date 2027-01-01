func isInside(_ n: Int, low: Int, high: Int) -> Bool {
    return n >= low && n <= high
}

func isOutside(_ n: Int, low: Int, high: Int) -> Bool {
    return !isInside(n, low: low, high: high)
}
