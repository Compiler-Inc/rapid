/// A parameter pack inside of a deep type: its arrays have a length that only the program knows.
func upon<Below: Layer, each Item: Layer>(_ below: Below, _ thickness: Int, _ items: repeat each Item) -> some Layer {
    Sheet(below: below, thickness: thickness)
}

func rows<each Item: Layer, Base: Layer>(_ base: Base, _ height: Int, _ items: repeat each Item) -> String {
    let row = upon(base.raised(1).raised(1), height, repeat each items)
    let more = upon(row.raised(1), 1, base, repeat each items, row)
    return measure(cover(Pair(left: base.raised(1).raised(1), right: row), 1).raised(1)) + " / " +
        measure(Pair(left: more.raised(1), right: base.raised(1).raised(1)).raised(2))
}
