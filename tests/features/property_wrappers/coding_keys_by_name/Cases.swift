import Foundation

// 1. Written String-backed CodingKeys with custom init(from:) using keyedBy + implicit member .count,
//    synthesized encode(to:), and body-only optional cast (previously cascaded to lw_optional.c:26).
struct CustomKeys: Codable {
    @Boxed var count: Int = 0
    var label: String = ""

    enum CodingKeys: String, CodingKey {
        case count = "total"
        case label
    }

    init(count: Int, label: String) {
        self.count = count
        self.label = label
    }

    init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        self._count = try c.decode(Boxed<Int>.self, forKey: .count)
        self.label = try c.decode(String.self, forKey: .label)
    }

    static var countKey: String { CodingKeys.count.stringValue }
    static var countRaw: String { CodingKeys.count.rawValue }
    static var countDesc: String { String(describing: CodingKeys.count) }
}

func isCustomKeys(_ x: Any) -> Bool {
    (x as? CustomKeys) != nil
}

// 2. Written CodingKey enum without explicit String raw type.
struct PlainKeys: Codable {
    @Boxed var value: Int = 1
    var tag: String = "t"

    enum CodingKeys: CodingKey {
        case value, tag
    }

    init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        self._value = try c.decode(Boxed<Int>.self, forKey: .value)
        self.tag = try c.decode(String.self, forKey: .tag)
    }

    static var valueKey: String { CodingKeys.value.stringValue }
}

// 3. Synthesized CodingKeys referenced by name.
struct SynthKeys: Encodable {
    @Boxed var item: Int = 7
    var note: String = "ok"
    static var itemKey: String { CodingKeys.item.stringValue }
    static var itemIntNil: Bool { CodingKeys.item.intValue == nil }
}

// 4. Written private CodingKeys accessed in both the type and a same-file extension.
struct PrivateKeys: Codable {
    @Boxed var score: Int = 3
    private enum CodingKeys: String, CodingKey { case score = "pts" }
    static var inType: String { CodingKeys.score.stringValue }
}

extension PrivateKeys {
    static var inExt: String { CodingKeys.score.stringValue }
}

// 5. Nested type whose synthesized CodingKeys are referenced from a same-file extension.
enum Outer {
    struct Inner: Codable {
        @Boxed var amount: Int = 9
    }
}

extension Outer.Inner {
    static var key: String { CodingKeys.amount.stringValue }
}

// 6. Unrelated nested enum with the same case name alongside wrapped CodingKeys.
struct WithSameCaseName: Codable {
    enum Kind { case value }

    @Boxed var value: Int = 0
    var kind: Kind = .value

    enum CodingKeys: String, CodingKey { case value = "v" }

    init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        self._value = try c.decode(Boxed<Int>.self, forKey: .value)
        self.kind = .value
    }

    func encode(to encoder: any Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(_value, forKey: .value)
    }
}

// 7. Another type's qualified CodingKeys in the same file.
struct Unrelated: Codable {
    var z: Int = 0
    enum CodingKeys: String, CodingKey { case z = "zed" }
}

func unrelatedKey() -> String {
    Unrelated.CodingKeys.z.stringValue
}

// 8. Public CodingKeys accessed from outside the type.
public struct PublicItem: Codable {
    @Boxed public var amount: Int = 4
    public enum CodingKeys: String, CodingKey { case amount = "amt" }
    public init(amount: Int) { self.amount = amount }
}

func publicKey() -> String {
    PublicItem.CodingKeys.amount.stringValue
}
