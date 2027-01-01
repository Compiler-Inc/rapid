struct Measure {
    var exact: Double
    var rough: Float
    var tag: Int8

    var gap: Double {
        return exact - Double(rough)
    }

    func scaled(by factor: Double) -> Measure {
        return Measure(exact: exact * factor, rough: rough * Float(factor), tag: tag)
    }
}

func rounded(_ value: Double) -> [Double] {
    return [
        value.rounded(),
        value.rounded(.up),
        value.rounded(.down),
        value.rounded(.towardZero),
        value.rounded(.toNearestOrEven),
    ]
}
