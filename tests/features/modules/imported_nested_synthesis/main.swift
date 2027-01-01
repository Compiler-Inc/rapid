import Library
extension Parcel { struct Item {} }
extension Envelope {
    enum Item {
        case number(Int)
    }
}
extension Envelope.Item: Equatable, Hashable {
    static func == (lhs: Self, rhs: Self) -> Bool {
        switch (lhs, rhs) {
        case (.number(let a), .number(let b)): return a == b
        }
    }
    var hashValue: Int {
        switch self { case .number(let n): return n }
    }
}
print(Set([Envelope.Item.number(1), .number(1)]).count)
