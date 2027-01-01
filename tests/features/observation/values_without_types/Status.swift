enum Status {
    case idle, busy
    case failed(String)

    var text: String {
        switch self {
        case .idle: "idle"
        case .busy: "busy"
        case .failed(let why): "failed: \(why)"
        }
    }
}

struct Window {
    var first = 1
    var last = 3
    static let wide = Window(first: 0, last: 100)
    var size: Int { last - first }
}

final class Shared: Sendable {
    static let main = Shared(limit: 12)
    let limit: Int
    init(limit: Int) { self.limit = limit }
}

func startingNames() -> [String: [Int]] { ["a": [1], "b": [2, 3]] }
