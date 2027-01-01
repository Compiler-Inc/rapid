func missing() -> Reading {
    Reading(values: (1, 2), tag: 3)
}

func extra() -> Reading {
    Reading(values: (1, 2, 3, 4), tag: 5)
}
