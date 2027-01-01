func caption(_ series: Series<Int>) -> String {
    let scaled = series.scaled(by: 3)
    return "\(series.kind()); \(scaled.title) peaks at \(scaled.peak)"
}

func genericKind<Point>(_ series: Series<Point>) -> String {
    return series.kind()
}

func distinctText(_ words: Series<String>, _ numbers: Series<Int>) -> String {
    return "\(words.distinct) \(numbers.distinct)"
}
