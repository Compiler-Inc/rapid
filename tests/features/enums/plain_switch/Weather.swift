func temperature(_ season: Season) -> Int {
    switch season {
    case .winter:
        return -12
    case .spring, .autumn:
        return 11
    default:
        return 29
    }
}

func isCold(_ season: Season) -> Bool {
    return season == .winter
}

func season(warmerThan limit: Int) -> Season {
    if temperature(.spring) > limit {
        return .spring
    }
    return temperature(.summer) > limit ? .summer : .winter
}
