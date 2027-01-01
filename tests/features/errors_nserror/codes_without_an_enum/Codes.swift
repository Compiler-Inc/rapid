import Foundation

/// Codes from an error enum of a header that has no name: each is a constant of the module.
func isNoFailure(_ error: any Error) -> Bool {
    let error = error as NSError
    return error.domain == NSURLErrorDomain && error.code == NSURLErrorCancelled
}

func words(_ code: Int) -> String {
    switch code {
    case NSURLErrorCancelled: "cancelled"
    case NSURLErrorTimedOut, NSURLErrorNotConnectedToInternet: "try again"
    case NSURLErrorUnknown: "unknown"
    default: "code \(code)"
    }
}
