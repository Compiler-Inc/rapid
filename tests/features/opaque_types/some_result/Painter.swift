func paint<P: Pattern>(_ pattern: P, count: Int) -> String {
    var row = ""
    for index in 0..<count {
        row += pattern.cell(index)
    }
    return row
}

func sampler() -> [String] {
    let wide = stripes(width: 4)
    var rows = [paint(wide, count: 10)]
    rows.append(paint(shifted(2, "=="), count: 7))
    rows.append(paint(Palette(mark: "o").main, count: 5))
    rows.append(wide.cell(5) + wide.cell(8))
    return rows
}

func evenTotal(_ limit: Int) -> Int {
    var total = 0
    for value in evenNumbers(upTo: limit) {
        total += value
    }
    return total
}
