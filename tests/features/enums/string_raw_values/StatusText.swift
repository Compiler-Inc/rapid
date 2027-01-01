func label(_ status: Status) -> String {
    switch status {
    case .active, .archived:
        return "<" + status.rawValue + ">"
    case .onHold:
        return "paused:" + status.rawValue
    case .waitingForReview:
        return "review:" + status.rawValue
    case .unknown:
        return "unknown:" + status.rawValue
    }
}

func isYes(_ character: Character) -> Bool? {
    guard let flag = Flag(rawValue: character) else { return nil }
    return flag == .yes
}
