import Foundation

struct Note {
    let text: String
}

struct Tag: RawRepresentable, Equatable, Hashable, Codable {
    let label: String
    let notes: [Note]

    var rawValue: String { label }

    init?(rawValue: String) {
        self.label = rawValue
        self.notes = [Note(text: "from:\(rawValue)")]
    }
}

struct Code: RawRepresentable, Equatable, Hashable {
    typealias RawValue = String
    let value: Int
    let notes: [Note]

    var rawValue: String { String(value) }

    init?(rawValue: String) {
        guard let v = Int(rawValue) else { return nil }
        self.value = v
        self.notes = []
    }
}

struct Level: RawRepresentable, Equatable, Hashable, Codable {
    let rawValue: Int
    let notes: [Note]

    init?(rawValue: Int) {
        self.rawValue = rawValue
        self.notes = []
    }
}

final class Handle: RawRepresentable, Equatable, Hashable, Codable {
    let rawValue: String
    let notes: [Note]

    required init?(rawValue: String) {
        self.rawValue = rawValue
        self.notes = []
    }
}

func rawSummary() -> String {
    let a = Tag(rawValue: "ok")!
    let b = Tag(rawValue: "ok")!
    let c = Tag(rawValue: "no")!
    var tags: Set<Tag> = []
    tags.insert(a)
    tags.insert(b)
    tags.insert(c)

    let c1 = Code(rawValue: "200")!
    let c2 = Code(rawValue: "200")!
    var codes: Set<Code> = []
    codes.insert(c1)
    codes.insert(c2)

    let l = Level(rawValue: 7)!
    let h1 = Handle(rawValue: "x")!
    let h2 = Handle(rawValue: "x")!

    let encodedTag = (try? JSONEncoder().encode(a)).flatMap { String(data: $0, encoding: .utf8) } ?? "err"
    let decodedTag = (try? JSONDecoder().decode(Tag.self, from: Data(encodedTag.utf8)))?.rawValue ?? "err"
    let encodedLevel = (try? JSONEncoder().encode(l)).flatMap { String(data: $0, encoding: .utf8) } ?? "err"

    return "\(a == b) \(a == c) \(tags.count) \(c1 == c2) \(codes.count) \(encodedTag) \(decodedTag) \(encodedLevel) \(h1 == h2)"
}
