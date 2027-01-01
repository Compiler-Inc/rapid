import CoreLocation
import Foundation
import LocalAuthentication

/// The domain that a framework gives its errors, asked from the struct that importing makes for them.
func kind(_ error: any Error) -> String {
    let error = error as NSError
    switch error.domain {
    case CLError.errorDomain: return "location \(error.code)"
    case LAError.errorDomain where error.code == LAError.Code.userCancel.rawValue: return "cancelled"
    case LAError.errorDomain: return "authentication \(error.code)"
    default: return "other \(error.code)"
    }
}

func domains() -> [String] {
    [CLError.errorDomain, LAError.errorDomain]
}
