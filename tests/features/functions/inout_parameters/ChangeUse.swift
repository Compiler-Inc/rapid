func reshape(_ box: inout Box) {
    widen(&box.width)
    bump(&box.counts[1], by: -40)
    box.label += "?"
    box.tag = -box.tag
}

func bumpEvery(_ values: inout [Int]) {
    for index in values.indices {
        bump(&values[index], by: index * 100)
    }
    values.append(-1)
}

func shrinkArea(of box: inout Box) {
    widen(&box.area)
}

func clear(_ text: inout String?) -> Bool {
    let had = text != nil
    text = had ? nil : "filled"
    return had
}
