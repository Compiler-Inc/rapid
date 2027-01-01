enum Step {
    case walk(Int)
    case ride(line: String, stops: Int)
    case wait
}

enum Ending { case found(Int), none }

func one(_ step: Step?) -> String {
    switch step {
    case .walk(let n) where n > 9: "far"
    case .walk(let n): "walk \(n)"
    case .ride(let line, stops: 1): "\(line), one stop"
    case let .ride(line, stops): "\(line), \(stops) stops"
    case .wait: "wait"
    case .none: "nothing"
    }
}

func two(_ step: Step??) -> String {
    switch step {
    case .walk(let n): "walk \(n)"
    case .some(.ride(let line, _)): line
    case .none: "outer"
    case .some(.none): "inner"
    default: "other"
    }
}

func distance(_ steps: [Step?]) -> Int {
    var sum = 0
    for case .walk(let n) in steps { sum += n }
    if case .ride(_, let stops) = steps.last ?? nil { sum += stops * 10 }
    guard case .walk(let first) = steps.first else { return sum }
    return sum + first
}

/* The `none` of the Optional hides the one inside. */
func ending(_ e: Ending?) -> String {
    switch e {
    case .found(let n): "found \(n)"
    case .some(.none): "inside"
    case Optional.none: "outside"
    }
}
