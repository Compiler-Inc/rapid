enum Heat {
    case low(Int)
    case high
    case off
}

@StepBuilder
func recipe(vegan: Bool, heat: Heat) -> [Step] {
    "wash"
    if vegan {
        Step(name: "tofu", minutes: 12)
    } else {
        Step(name: "egg", minutes: 7)
        "peel"
    }
    switch heat {
    case .low(let minutes):
        Step(name: "simmer", minutes: minutes)
    case .high:
        "fry"
        "turn"
    case .off:
        "chill"
    }
}

func outline(_ steps: [Step]) -> String {
    var text = ""
    var total = 0
    for step in steps {
        text += step.name + " "
        total += step.minutes
    }
    return text + "\(total)"
}
