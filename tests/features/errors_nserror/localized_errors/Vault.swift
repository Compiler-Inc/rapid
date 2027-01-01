import Foundation

struct Vault {
    var lockedMinutes = 0

    func open(code: String) throws -> Int {
        if lockedMinutes > 0 { throw VaultError.locked(minutes: lockedMinutes) }
        switch code {
        case "1234":
            return 77
        case "":
            throw VaultError.empty
        case "fault":
            throw SensorFault(errorCode: 88, place: "hinge")
        case "legacy":
            throw NSError(domain: "vault.legacy", code: -40, userInfo: [NSLocalizedDescriptionKey: "Old vault", "depth": 3.5])
        default:
            throw VaultError.wrongCode(code)
        }
    }
}

func attempt(_ vault: Vault, _ code: String) -> String {
    do {
        return "opened \(try vault.open(code: code))"
    } catch let error as VaultError {
        return "vault: \(error.localizedDescription), \(error.recoverySuggestion ?? "no advice")"
    } catch {
        let bridged = error as NSError
        let depth = bridged.userInfo["depth"] as? Double ?? 0
        let place = bridged.userInfo["place"] as? String ?? "nowhere"
        return "\(bridged.domain) \(bridged.code) \(bridged.localizedDescription) \(depth) \(place)"
    }
}
