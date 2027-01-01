func heading(_ item: any Titled) -> String {
    return "[\(item.title)]"
}

func line(_ item: any Priced, count: Int) -> String {
    return heading(item) + " \(item.price) x \(count) = \(item.total(for: count))"
}

func taxedLine(_ item: any Taxed, count: Int) -> String {
    let tax = item.total(for: count) * Double(item.taxPercent) / 100
    return line(item, count: count) + " tax \(tax)"
}
