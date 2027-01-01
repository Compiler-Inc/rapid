import SwiftUI
/// Code that is not async and on no actor may use what is on the main actor since before concurrency: with a warning.
struct Card: View {
    let title: String
    var lines = 1
    var body: some View { Text(title).lineLimit(lines) }
    var summary: String { "\(title), \(lines)" }
    func longer(by n: Int) -> Card { Card(title: title, lines: lines + n) }
}
@preconcurrency @MainActor class Counter {
    var count = 0
    static var made = 0
    func add(_ n: Int) -> Int { count += n; return count }
    subscript(n: Int) -> Int { count * n }
}
final class Doubler: Counter {
    override func add(_ n: Int) -> Int { super.add(2 * n) }
}

func summaries(_ all: [Card]) -> [String] { all.map { $0.summary } }
func longer(_ card: Card) -> String { card.longer(by: 2).summary }
func use(_ counter: Counter) -> Int {
    counter.count = 5
    Counter.made += 1
    return counter.add(3) + counter[2] + Counter.made
}
public func report() -> [String] {
    [summaries([Card(title: "a"), Card(title: "b", lines: 3)]).joined(separator: "; "), longer(Card(title: "c")),
     "\(use(Counter())) \(use(Doubler()))"]
}
