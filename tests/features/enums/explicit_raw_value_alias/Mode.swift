import Foundation

@objc enum Mode: Int, RawRepresentable {
    case quiet
    case loud

    typealias RawValue = String

    var rawValue: RawValue {
        switch self {
        case .quiet: return "quiet"
        case .loud: return "loud"
        }
    }

    init?(rawValue: RawValue) {
        switch rawValue {
        case "quiet": self = .quiet
        case "loud": self = .loud
        default: return nil
        }
    }
}

@objc enum Tone: Int {
    case low
    case high

    typealias RawValue = String

    var rawValue: RawValue {
        switch self {
        case .low: return "low"
        case .high: return "high"
        }
    }

    init?(rawValue: RawValue) {
        switch rawValue {
        case "low": self = .low
        case "high": self = .high
        default: return nil
        }
    }
}

extension String {
    init(template: String, values: [String: CustomStringConvertible]) {
        self.init(describing: values.reduce(template) { (acc: String, pair: (key: String, value: CustomStringConvertible)) -> String in
            acc.replacingOccurrences(of: "{\(pair.key)}", with: pair.value.description)
        })
    }
}
