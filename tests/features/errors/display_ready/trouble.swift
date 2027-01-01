import Foundation

public enum Remedy: Equatable, Sendable {
    case signIn
    case update
}

public enum Severity: Equatable, Sendable {
    case passing(wait: TimeInterval?)
    case lasting
    case blocked(Remedy)
    case dropped
}

public protocol Graded: Error {
    var severity: Severity { get }
    var text: String { get }
    var code: String? { get }
}

public enum Offer: Equatable, Sendable {
    case again
    case signIn
    case update
}

public struct Trouble: Equatable, Sendable {
    public let severity: Severity
    public let text: String
    public let code: String?

    public init(severity: Severity, text: String, code: String? = nil) {
        self.severity = severity
        self.text = text
        self.code = code
    }

    public init(_ error: any Error) {
        if let graded = error as? Graded {
            self.init(severity: graded.severity, text: graded.text, code: graded.code)
        } else if error is CancellationError {
            self.init(severity: .dropped, text: "")
        } else if let urlError = error as? URLError {
            self.init(urlError)
        } else {
            self.init(severity: .lasting, text: Trouble.plain)
        }
    }

    private init(_ urlError: URLError) {
        switch urlError.code {
        case .notConnectedToInternet, .networkConnectionLost:
            self.init(severity: .passing(wait: nil), text: String(
                localized: "No line\u{2019}s up.",
                bundle: .main,
                comment: "Said without a network"
            ))
        case .timedOut:
            self.init(severity: .passing(wait: 2.5), text: String(localized: "Slow.", bundle: .main, comment: "Late"))
        case .cancelled:
            self.init(severity: .dropped, text: "")
        default:
            self.init(severity: .passing(wait: nil), text: "Other")
        }
    }

    public static let plain = String(
        localized: "It broke.",
        bundle: .main,
        comment: "Said for anything else"
    )

    public var offer: Offer? {
        switch severity {
        case .passing: .again
        case .blocked(.signIn): .signIn
        case .blocked(.update): .update
        case .lasting, .dropped: nil
        }
    }

    public var isPassing: Bool {
        if case .passing = severity {
            return true
        }
        return false
    }
}

public protocol TroubleCarrier {
    static func trouble(_ trouble: Trouble) -> Self
}
