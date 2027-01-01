import Foundation

@objc
public enum DisplayMode: Int, RawRepresentable {
    case hidden
    case brief
    case full

    public typealias RawValue = String

    public var rawValue: RawValue {
        switch self {
        case .hidden:
            return "hidden"
        case .brief:
            return "brief"
        case .full:
            return "full"
        }
    }

    public init?(rawValue: RawValue) {
        switch rawValue {
        case "hidden":
            self = .hidden
        case "brief":
            self = .brief
        case "full":
            self = .full
        default:
            return nil
        }
    }
}

enum Axis: Int {
    case horizontal
    case vertical

    typealias RawValue = String

    var rawValue: RawValue {
        switch self {
        case .horizontal:
            return "horizontal"
        case .vertical:
            return "vertical"
        }
    }

    init?(rawValue: RawValue) {
        switch rawValue {
        case "horizontal":
            self = .horizontal
        case "vertical":
            self = .vertical
        default:
            return nil
        }
    }
}

enum Notice: Int {
    case opened
    case closed
}

extension Notice: RawRepresentable {
    typealias RawValue = String

    var rawValue: RawValue {
        switch self {
        case .opened:
            return "opened"
        case .closed:
            return "closed"
        }
    }

    init?(rawValue: RawValue) {
        switch rawValue {
        case "opened":
            self = .opened
        case "closed":
            self = .closed
        default:
            return nil
        }
    }
}

enum SameRawAlias: Int, RawRepresentable {
    case low = 1
    case high = 2

    typealias RawValue = Int
}
