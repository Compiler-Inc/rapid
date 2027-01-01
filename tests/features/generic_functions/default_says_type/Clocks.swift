struct Beats { let count: Int
    static func beats(_ n: Int) -> Beats { Beats(count: n) }
}
struct Grains { let count: Int
    static func grains(_ n: Int) -> Grains { Grains(count: n) }
}

protocol Pace {
    associatedtype Step
    func text(_ step: Step) -> String
}
struct Drum: Pace {
    func text(_ step: Beats) -> String { "\(step.count) beats" }
}
struct Hourglass: Pace {
    func text(_ step: Grains) -> String { "\(step.count) grains" }
}
extension Pace where Self == Drum { static var drum: Drum { Drum() } }
extension Pace where Self == Hourglass { static var hourglass: Hourglass { Hourglass() } }

/// Only the default of `pace` says what a `Step` is.
func rest<P: Pace>(for step: P.Step, slack: P.Step? = nil, pace: P = .drum) -> String {
    pace.text(step) + (slack.map { " and " + pace.text($0) } ?? "")
}
