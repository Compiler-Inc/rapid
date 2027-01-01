func stepped(_ m: Mixed, by n: Int) -> Mixed {
    return Mixed(small: m.small, wide: m.wide, word: m.word, byte: m.byte, total: m.total + n)
}

func smallest(_ m: Mixed) -> Int8 {
    return m.small
}

func widest(_ m: Mixed) -> UInt32 {
    return m.word
}
