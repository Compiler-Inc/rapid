protocol StringToken: RawRepresentable, Equatable, Hashable {}

enum MediaKind: StringToken {
    case text
    case binary
    case custom(String)

    init?(rawValue: String) {
        switch rawValue {
        case "text":
            self = .text
        case "binary":
            self = .binary
        default:
            if rawValue.isEmpty { return nil }
            self = .custom(rawValue)
        }
    }

    var rawValue: String {
        switch self {
        case .text:
            return "text"
        case .binary:
            return "binary"
        case .custom(let value):
            return value
        }
    }
}

enum TagKind: Equatable, Hashable {
    case primary
    case labeled(String)
}

extension TagKind: RawRepresentable {
    init?(rawValue: String) {
        switch rawValue {
        case "primary":
            self = .primary
        default:
            if rawValue.isEmpty { return nil }
            self = .labeled(rawValue)
        }
    }

    var rawValue: String {
        switch self {
        case .primary:
            return "primary"
        case .labeled(let value):
            return value
        }
    }
}

enum RouteKind: RawRepresentable, Equatable {
    case home
    case named(String)

    typealias RawValue = String

    init?(rawValue: RawValue) {
        switch rawValue {
        case "home":
            self = .home
        default:
            if rawValue.isEmpty { return nil }
            self = .named(rawValue)
        }
    }

    var rawValue: RawValue {
        switch self {
        case .home:
            return "home"
        case .named(let value):
            return value
        }
    }
}
