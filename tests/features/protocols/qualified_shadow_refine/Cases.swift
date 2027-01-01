public import Foundation

public protocol ReportedError: Foundation.LocalizedError {
    var errorDescription: String { get }
}

public extension ReportedError {
    var errorDescription: String? {
        return (errorDescription as String)
    }
}

internal protocol LocalizedError {
    var useReportedInstead: Void { get }
}

struct Writer {
    enum Error: ReportedError {
        case missing(String)
        var errorDescription: String {
            switch self {
            case .missing(let name): return "missing:\(name)"
            }
        }
        var recoverySuggestion: String? {
            return "retry"
        }
    }

    func run(_ fail: Bool) throws -> String {
        if fail { throw Error.missing("note") }
        return "ok"
    }
}

func describeReported(_ error: any Error) -> String {
    if let reported = error as? (any ReportedError) {
        return "\(reported.errorDescription)|\(reported.recoverySuggestion ?? "-")"
    }
    return "other"
}
