import SwiftUI

final class Calls { var made = 0 }

/* The implicit init assigns the first values, and only they say which State it is. */
private struct Dimmed: ViewModifier {
    @Environment(\.isEnabled) private var isEnabled
    let title: String
    @State private var level = [0.25, 0.5].max() ?? 1
    @State private var calls = Calls()
    func body(content: Content) -> some View { content.opacity(isEnabled ? level : 1) }
    var shown: String { "\(title) \(level) \(calls.made)" }
}

struct Bag {
    let title: String
    var seen: Set = [1, 2]
    var names: Dictionary = ["a": 1]
    private(set) lazy var total = seen.reduce(0, +) + names.count
}

@MainActor func run() {
    print(Dimmed(title: "dim").shown)
    var bag = Bag(title: "one"), other = Bag(title: "two", seen: [7], names: [:])
    print(bag.title, bag.total, other.title, other.total)
}
