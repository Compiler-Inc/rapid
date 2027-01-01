func raised(_ r: Reading) -> Reading {
    return Reading(valid: r.valid, level: r.level * 2, high: r.low, low: r.high)
}
