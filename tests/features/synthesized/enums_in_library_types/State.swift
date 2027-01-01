import Combine

struct Page: Equatable {
    enum State: Equatable {
        case plane(Content)
        case blocked
        case missing(String)
    }
    enum Side { case left, right }

    var state: Just<State>
    var side: Just<Side>
    var level: Just<Level>
}

enum Level: String { case one, two }

struct Content: Equatable {
    let id: Int
}
