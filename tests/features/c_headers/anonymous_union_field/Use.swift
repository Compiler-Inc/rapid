import AnonUnionField

func readI(_ h: Holder) -> Int32 {
    h.i
}

func runAnonUnion() -> String {
    var h = Holder()
    h.kind = 1
    h.i = 42
    return "\(h.kind) \(h.i) \(readI(h))"
}
