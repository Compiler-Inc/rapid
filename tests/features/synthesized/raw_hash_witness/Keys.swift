struct Record {
    let id: Int
    let revision: Int
}

struct RecordKey: RawRepresentable {
    let rawValue: Record
}

extension RecordKey: Equatable {
    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.rawValue.id == rhs.rawValue.id
    }
}

extension RecordKey: Hashable {
    func hash(into hasher: inout Hasher) {
        hasher.combine(rawValue.id)
    }
}

struct ProjectedKey: RawRepresentable, Hashable {
    let rawValue: Int
    var revision: Int = 0

    init(rawValue: Int) { self.rawValue = rawValue }
}

struct ComputedKey: Hashable {
    let id: Int
}

extension ComputedKey: RawRepresentable {
    var rawValue: Record { Record(id: id, revision: 0) }

    init(rawValue: Record) { id = rawValue.id }
}

struct Payload<T> {
    let value: T
}

extension Payload: Equatable where T: Equatable {}
extension Payload: Hashable where T: Hashable {}

struct ConditionalKey<T> {
    let payload: Payload<T>
    var revision = 0
}

extension ConditionalKey: RawRepresentable {
    var rawValue: Payload<T> { payload }

    init(rawValue: Payload<T>) { payload = rawValue }
}

extension ConditionalKey: Equatable where T: Equatable {}
extension ConditionalKey: Hashable where T: Hashable {}
