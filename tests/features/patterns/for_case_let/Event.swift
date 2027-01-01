enum Event {
    case tap(x: Int, y: Int)
    case key(Character)
    case wait(Double)
}

func typed(_ events: [Event]) -> String {
    var text = ""
    for case .key(let character) in events {
        text.append(character)
    }
    return text
}

func waited(_ events: [Event]) -> Double {
    var total = 0.0
    for case .wait(let seconds) in events where seconds > 0 {
        total += seconds
    }
    return total
}
