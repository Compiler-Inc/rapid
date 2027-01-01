extension CaseIterable where Self: RawRepresentable, RawValue == String {
    public var directRaw: String { self.rawValue }
    public var bareRaw: String { rawValue }
    public static func fromSelf(_ x: Self) -> String { x.rawValue }
    public static var mapped: [String] { allCases.map { $0.rawValue } }
    public static var mappedKP: [String] { allCases.map(\.rawValue) }
}

public enum Color: String, CaseIterable {
    case red, green, blue
}

public protocol MyIter {
    static var items: [Self] { get }
}
public protocol MyRaw {
    associatedtype RawValue
    var rawValue: RawValue { get }
}
extension MyIter where Self: MyRaw, RawValue == String {
    public var protoDirectRaw: String { self.rawValue }
    public static func protoFromSelf(_ x: Self) -> String { x.rawValue }
    public static var protoMapped: [String] { items.map { $0.rawValue } }
    public static var protoMappedKP: [String] { items.map(\.rawValue) }
}

public struct Tag: MyIter, MyRaw, Sendable {
    public let rawValue: String
    public static let items: [Tag] = [Tag(rawValue: "one"), Tag(rawValue: "two")]
}
