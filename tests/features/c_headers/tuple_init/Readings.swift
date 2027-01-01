func reading(_ x: Int32, _ y: Int32, _ z: Int32, _ gain: Double) -> Reading {
    Reading(tag: z, values: (x, y, z), gain: gain, pairs: ((1, 2), (3, 4)))
}

func flipped(_ source: Reading) -> Reading {
    Reading(tag: source.tag, values: source.values, gain: source.gain,
            pairs: (source.pairs.1, source.pairs.0))
}
