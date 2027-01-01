struct Distance {
    var meters: Double

    static let zero = Distance(meters: 0)
    static let lap = Distance(meters: 400)
    static let names = ["short", "middle", "long"]
    static let limit: Int16 = -300

    static var marathon: Distance {
        return Distance(meters: 42_195)
    }

    static func laps(_ count: Int) -> Distance {
        return Distance(meters: lap.meters * Double(count))
    }

    static func longest(_ first: Distance, _ second: Distance) -> Distance {
        return first.meters > second.meters ? first : second
    }
}
