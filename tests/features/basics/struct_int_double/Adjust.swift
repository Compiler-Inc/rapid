func adjusted(_ r: Reading, by factor: Double) -> Reading {
    return Reading(id: r.id + 100, value: r.value * factor)
}
