import Foundation

struct Visit {
    var name: String
    var day: Date
    var link: URL?
    var number: Int
}

nonisolated(unsafe) var last = Date(timeIntervalSince1970: 1_000)
let home = URL(string: "https://example.org/home")
nonisolated(unsafe) var token: UUID? = nil
nonisolated(unsafe) var visit = Visit(name: "first", day: Date(timeIntervalSince1970: 5), link: home, number: 3)
let bounds: (from: Date, to: Date) = (Date(timeIntervalSince1970: 0), Date(timeIntervalSince1970: 60))
let days = [Date(timeIntervalSince1970: 1), Date(timeIntervalSince1970: 2), last]

enum Settings {
    static let start = Date(timeIntervalSince1970: 77)
    nonisolated(unsafe) static var visits: [Visit] = [visit, Visit(name: "second", day: start, link: nil, number: 4)]
    nonisolated(unsafe) static var place: URL = home!.appendingPathComponent("room")
}

enum Counter {
    nonisolated(unsafe) static var opened: Date?
    nonisolated(unsafe) static var range = Date(timeIntervalSince1970: 1)...Date(timeIntervalSince1970: 9)
}

func later(_ seconds: TimeInterval) -> Date {
    last += seconds
    return last
}

func move(_ day: inout Date, by seconds: TimeInterval) { day.addTimeInterval(seconds) }
