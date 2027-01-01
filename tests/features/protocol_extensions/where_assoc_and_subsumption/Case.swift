protocol Described {
    var label: String { get }
    static var labels: [String] { get }
}

extension Described where Self: CaseIterable, Self: RawRepresentable, RawValue: Described {
    static var labels: [String] {
        return allCases.map { $0.rawValue.label }
    }
}

enum Inner: String, Described {
    case one
    case two
    var label: String { rawValue.uppercased() }
    static var labels: [String] { ["ONE", "TWO"] }
}

enum Outer: CaseIterable, RawRepresentable, Described {
    case one
    case two
    var rawValue: Inner {
        switch self {
        case .one: return .one
        case .two: return .two
        }
    }
    init?(rawValue: Inner) {
        switch rawValue {
        case .one: self = .one
        case .two: self = .two
        }
    }
    var label: String { rawValue.label }
}

func run() -> String {
    Outer.labels.joined(separator: ",")
}
