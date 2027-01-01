import Foundation

enum Page: Hashable, Sendable {
    case home
    case entry(EntryKey)
    case report(Report, name: String? = nil)
    case item(Item, image: URL? = nil, next: Next = .openList)
    case talk(Talk)
    case settings(Setting)
    case planned(Planned)
}

struct EntryKey: Hashable, Sendable { var text: String }
struct Report: Hashable, Sendable { var id: Int }
struct Item: Hashable, Sendable { var id: Int; var isRare = false }

enum Next: Hashable, Sendable {
    case openList
    case goBack
}

enum Talk: Hashable, Sendable {
    case start(question: String?, isLink: Bool)
    case message(String, query: String?, found: Found? = nil)
}

enum Found: String, Hashable, Sendable {
    case text
    case thought
}

enum Setting: Hashable, Sendable, CaseIterable {
    case account
    case credits
}

extension Page {
    static func talk(question: String?) -> Self {
        .talk(.start(question: question, isLink: false))
    }
}

extension Page: Identifiable {
    var id: Self {
        self
    }
}
