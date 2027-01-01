import Foundation

/// Types with parts whose size belongs to a library: only the running program knows how large a mark is.
struct Mark {
    let name: String
    let day: Date
    let link: URL?
    var count = 0
}

enum Source {
    case unknown
    case page(URL, seen: Date)
}

extension Mark {
    // Used before it is written, and needs the ones below.
    static let all = [first, later(second, by: 60)]
    private static let first = Mark(name: "first", day: start, link: nil)
    private static let second = Mark(name: "second", day: start, link: URL(string: "https://example.com/a"))
    static let start = Date(timeIntervalSince1970: 1_000)
    static let nobody: Mark? = nil

    private static func later(_ mark: Mark, by seconds: Double) -> Mark {
        Mark(name: mark.name + "+", day: mark.day.addingTimeInterval(seconds), link: mark.link, count: 1)
    }
}
