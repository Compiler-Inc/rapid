struct Holder {}

extension Holder {
    typealias Entries = [String: Entry]

    enum Entry {
        case text(String)
        case convertible(any CustomStringConvertible & Sendable)
        case map(Entries)
        case list([Entries.Value])
    }
}

extension Holder.Entry: Equatable {
    static func == (lhs: Holder.Entries.Value, rhs: Holder.Entries.Value) -> Bool {
        switch (lhs, rhs) {
        case (.text(let a), .text(let b)):
            return a == b
        case (.convertible(let a), .convertible(let b)):
            return a.description == b.description
        case (.map(let a), .map(let b)):
            return a == b
        case (.list(let a), .list(let b)):
            return a == b
        default:
            return false
        }
    }
}
