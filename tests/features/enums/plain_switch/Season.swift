enum Season {
    case spring
    case summer
    case autumn, winter
}

func months(in season: Season) -> String {
    switch season {
    case .spring:
        return "mar apr may"
    case .summer:
        return "jun jul aug"
    case .autumn:
        return "sep oct nov"
    case .winter:
        return "dec jan feb"
    }
}

func next(after season: Season) -> Season {
    switch season {
    case .spring: return .summer
    case .summer: return .autumn
    case .autumn: return .winter
    case .winter: return .spring
    }
}
