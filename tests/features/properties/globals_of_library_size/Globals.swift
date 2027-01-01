import Foundation

let small = Date(timeIntervalSince1970: 5)
let source = Source.page(URL(string: "https://example.com/b")!, seen: small)
let (left, number) = (Mark(name: "left", day: small, link: nil), 7)
let pair = (small, "pair")

@MainActor var changing = Mark(name: "changing", day: small, link: nil)
@MainActor var latest: Mark?

@MainActor
func change(_ times: Int) {
    for _ in 0..<times {
        changing.count += 2
    }
    latest = changing
    changing = Mark(name: changing.name + "!", day: changing.day.addingTimeInterval(1), link: URL(string: "https://example.com/c"), count: changing.count)
}

/// Reads the variables of the top-level code, which stand in an object of another file.
@MainActor
func readTopLevel() -> String {
    top.count += 1
    return "\(top.name) \(top.count) \(topDay.timeIntervalSince1970)"
}
