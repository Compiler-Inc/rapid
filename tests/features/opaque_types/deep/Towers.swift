/// Every level needs the metadata and the table of the level below it.
func plainTower() -> String {
    let tower = Ground(height: 1).raised(1).raised(2).raised(3).raised(4).raised(5).raised(6).raised(7).raised(8)
        .raised(9).raised(10).raised(11).raised(12).raised(13).raised(14).raised(15).raised(16)
        .raised(17).raised(18).raised(19).raised(20).raised(21).raised(22).raised(23).raised(24)
    return measure(tower)
}

func genericTower<Base: Layer>(on base: Base) -> String {
    let tower = base.raised(1).raised(2).raised(3).raised(4).raised(5).raised(6).raised(7).raised(8)
        .raised(9).raised(10).raised(11).raised(12).raised(13).raised(14).raised(15).raised(16)
        .raised(17).raised(18).raised(19).raised(20).raised(21).raised(22).raised(23).raised(24)
    return measure(tower)
}

func writtenOut<Base: Layer>(on base: Base) -> String {
    let one = Sheet(below: Sheet(below: Sheet(below: Sheet(below: base, thickness: 1), thickness: 2), thickness: 3), thickness: 4)
    let two = Sheet(below: Sheet(below: Sheet(below: Sheet(below: one, thickness: 5), thickness: 6), thickness: 7), thickness: 8)
    let three = Sheet(below: Sheet(below: Sheet(below: Sheet(below: two, thickness: 9), thickness: 10), thickness: 11), thickness: 12)
    let four = Sheet(below: Sheet(below: Sheet(below: Sheet(below: three, thickness: 13), thickness: 14), thickness: 15), thickness: 16)
    return measure(four)
}

/// The same part stands on both sides, so its size doubles with each level and its name does not end soon.
func wide<Base: Layer>(on base: Base) -> String {
    measure(base.doubled.doubled.doubled.raised(1).doubled)
}

func mixed<Base: Layer>(on base: Base) -> String {
    let inner = beside(base.raised(1).raised(2), Ground(height: 4).raised(3))
    let outer = Pair(left: inner.raised(5).raised(6), right: Pair(left: base, right: inner))
    return measure(outer.raised(7)) + " / " + measure(Pair(left: outer, right: outer))
}
