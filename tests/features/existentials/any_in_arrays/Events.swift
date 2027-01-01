protocol Event {
    var minute: Int { get }
    func text() -> String
}

struct Goal: Event {
    let minute: Int
    let scorer: String
    let own: Bool

    func text() -> String {
        return own ? "own goal by \(scorer)" : "goal by \(scorer)"
    }
}

struct Weather: Event {
    let minute: Int
    let wind: (Double, Double, Double)
    let note: String

    func text() -> String {
        return "\(note) \(wind.0) \(wind.1) \(wind.2)"
    }
}

struct Whistle: Event {
    let minute: Int
    func text() -> String { return "whistle" }
}
