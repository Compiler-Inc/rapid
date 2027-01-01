import Foundation

struct Inner: Codable, Hashable {
    let id: Int
    let name: String
}

struct Outer: Codable, Hashable {
    let items: [Inner]
    let map: [String: Inner]
    let nested: [[Inner]]
    let tags: Set<Inner>
    let maybeTags: Set<Inner>?
}

struct OuterWithDefault: Decodable {
    var items: [Inner] = []
}

final class Box: Decodable {
    let items: [Inner]
}

enum Payload: Decodable {
    case list([Inner])
}

struct Empty: Decodable {}

enum RawCode: Int, Codable {
    case ok = 1
    case err = 2
}

nonisolated protocol Makeable {
    init()
}

nonisolated protocol MakeableMA {
    init(items: [Inner])
}

nonisolated final class NonSendableBox {}
nonisolated struct PlainPair { let x: Int }
nonisolated struct NonSendablePair { let box: NonSendableBox }
public nonisolated struct PublicPlainPair { let x: Int }

struct MakeMA: Makeable { var items: [Inner] = [] }
struct MakeMAMW: MakeableMA { let items: [Inner] }
struct MakeNS: Makeable { var items: [NonSendableBox] = [] }
struct MakeNIS: Makeable { var items: [PlainPair] = [] }
struct MakeNISBad: Makeable { var items: [NonSendablePair] = [] }
struct MakeNISPub: Makeable { var items: [PublicPlainPair] = [] }

nonisolated func rawCodeValue(_ n: Int) -> Int {
    (RawCode(rawValue: n) ?? .err).rawValue
}

func runDecodableCollections() throws -> [String] {
    let json = """
    {
      "items": [{"id": 1, "name": "a"}, {"id": 2, "name": "b"}],
      "map": {"first": {"id": 3, "name": "c"}},
      "nested": [[{"id": 4, "name": "d"}]],
      "tags": [{"id": 5, "name": "e"}],
      "maybeTags": [{"id": 6, "name": "f"}]
    }
    """
    let decoded = try JSONDecoder().decode(Outer.self, from: Data(json.utf8))
    let roundTrip = try JSONDecoder().decode(Outer.self, from: JSONEncoder().encode(decoded))
    let def = try JSONDecoder().decode(OuterWithDefault.self, from: Data(#"{"items":[{"id":7,"name":"g"}]}"#.utf8))
    let box = try JSONDecoder().decode(Box.self, from: Data(#"{"items":[{"id":8,"name":"h"}]}"#.utf8))
    let payload = try JSONDecoder().decode(Payload.self, from: Data(#"{"list":{"_0":[{"id":9,"name":"i"}]}}"#.utf8))
    _ = try JSONDecoder().decode(Empty.self, from: Data(#"{}"#.utf8))
    var payloadText = "bad"
    if case .list(let xs) = payload {
        payloadText = xs.map { "\($0.id):\($0.name)" }.joined(separator: ",")
    }
    let m1 = MakeMA()
    let m2 = MakeMAMW(items: [])
    let m3 = MakeNS()
    let m4 = MakeNIS()
    let m5 = MakeNISBad()
    let m6 = MakeNISPub()
    return [
        "\(decoded == roundTrip) \(decoded.hashValue == roundTrip.hashValue)",
        decoded.items.map { "\($0.id):\($0.name)" }.joined(separator: ","),
        decoded.map["first"].map { "\($0.id):\($0.name)" } ?? "nil",
        decoded.nested.map { $0.map { "\($0.id):\($0.name)" }.joined(separator: ",") }.joined(separator: "|"),
        decoded.tags.map { "\($0.id):\($0.name)" }.sorted().joined(separator: ","),
        (decoded.maybeTags ?? []).map { "\($0.id):\($0.name)" }.sorted().joined(separator: ","),
        def.items.map { "\($0.id):\($0.name)" }.joined(separator: ","),
        box.items.map { "\($0.id):\($0.name)" }.joined(separator: ","),
        payloadText,
        "\(rawCodeValue(1)) \(rawCodeValue(9))",
        "\(m1.items.count) \(m2.items.count) \(m3.items.count) \(m4.items.count) \(m5.items.count) \(m6.items.count)",
    ]
}
