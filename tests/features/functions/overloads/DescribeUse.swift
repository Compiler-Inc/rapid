func describeAll() -> [String] {
    let count = 14
    let missing: Int? = nil
    let present: Int? = 8
    var lines: [String] = []
    lines.append(describe(count))
    lines.append(describe(-2.75))
    lines.append(describe("word"))
    lines.append(describe(count > 20))
    lines.append(describe([count, count, 3]))
    lines.append(describe(missing))
    lines.append(describe(present))
    lines.append(describe(value: 31))
    lines.append(describe(count, twice: true))
    return lines
}

func travel(_ marker: Marker) -> Marker {
    var copy = marker
    copy.move(to: 60)
    copy.move(by: 4)
    copy.move(by: 1.5)
    return copy
}
