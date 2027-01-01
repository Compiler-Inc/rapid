import Foundation

enum VaultError: Error {
    case locked(minutes: Int)
    case wrongCode(String)
    case empty
}

extension VaultError: LocalizedError {
    var errorDescription: String? {
        switch self {
        case .locked(let minutes):
            return "Locked for \(minutes) minutes"
        case .wrongCode(let code):
            return "Code \(code) is wrong"
        case .empty:
            return "Nothing inside"
        }
    }

    var recoverySuggestion: String? {
        if case .locked = self { return "Wait" }
        return nil
    }
}

struct SensorFault: CustomNSError {
    static let errorDomain = "sensor.fault"
    let errorCode: Int
    let place: String

    var errorUserInfo: [String: Any] {
        return ["place": place, NSLocalizedDescriptionKey: "Fault in \(place)"]
    }
}
