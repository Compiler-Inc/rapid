import Foundation

enum Phase { case idle, running(Int), done }

extension Phase: Equatable {
    static func == (a: Phase, b: Phase) -> Bool {
        switch (a, b) {
        case (.idle, .idle), (.done, .done): true
        case let (.running(x), .running(y)): x / 10 == y / 10
        default: false
        }
    }
}

enum Tab: String { case home, chat, trips }

struct Tag: Hashable { var id: String; var rank: Int }

final class Card: Equatable {
    let id: Int
    init(_ id: Int) { self.id = id }
    static func == (a: Card, b: Card) -> Bool { a.id == b.id }
    static func != (a: Card, b: Card) -> Bool { !(a == b) }
}

struct Money { var cents: Int }

func == (a: Money, b: Int) -> Bool { a.cents == b * 100 }
func < (a: Money, b: Money) -> Bool { a.cents < b.cents }

struct Call { var phase: Phase; var tab: Tab?; var tag: Tag? }
