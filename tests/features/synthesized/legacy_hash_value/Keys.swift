class Revision<Payload>: Hashable {
    private let index: Int
    let payload: Payload

    init(_ index: Int, _ payload: Payload) {
        self.index = index
        self.payload = payload
    }

    var hashValue: Int { index }

    static func == (lhs: Revision<Payload>, rhs: Revision<Payload>) -> Bool {
        lhs.index == rhs.index
    }
}

protocol ObjectKey: AnyObject, Hashable {}

extension ObjectKey {
    static func == (lhs: Self, rhs: Self) -> Bool { lhs === rhs }
    var hashValue: Int { ObjectIdentifier(self).hashValue }
}

final class Stamp: ObjectKey {}
