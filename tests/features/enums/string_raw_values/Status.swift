enum Status: String {
    case active
    case onHold = "on-hold"
    case archived
    case waitingForReview = "waiting for a second review"
    case unknown = ""
}

enum Flag: Character {
    case yes = "y"
    case no = "n"
}

func parse(_ words: [String]) -> [Status] {
    var result: [Status] = []
    for word in words {
        if let status = Status(rawValue: word) {
            result.append(status)
        }
    }
    return result
}
