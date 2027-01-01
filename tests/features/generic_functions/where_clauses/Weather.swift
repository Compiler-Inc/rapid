struct Reading: Equatable {
    var station: String
    var degrees: Int
}

func sharedReadings(_ a: [Reading], _ b: [Reading]) -> Int {
    return countMatches(a, b)
}

func rangeText(_ readings: [Reading]) -> String {
    let degrees = readings.map { $0.degrees }
    guard let range = spread(degrees) else {
        return "no readings"
    }
    return "\(range.low) to \(range.high), sum \(sum(degrees))"
}
