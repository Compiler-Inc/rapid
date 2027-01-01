func stripSuffix(_ data: [UInt8], suffix: [UInt8]) -> [UInt8] {
    let trimmed = (data.suffix(suffix.count) == suffix) ? data.dropLast(suffix.count) : data
    return trimmed
}

func runTernaryDropLast() -> [[UInt8]] {
    return [
        stripSuffix([1, 2, 3, 10], suffix: [10]),
        stripSuffix([1, 2, 3], suffix: [10]),
        stripSuffix([10, 13], suffix: [10, 13]),
    ]
}
