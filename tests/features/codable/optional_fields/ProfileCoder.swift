import Foundation

struct ProfileCoder {
    func text(for profile: Profile) throws -> String {
        let encoder = JSONEncoder()
        encoder.outputFormatting = .sortedKeys
        return String(decoding: try encoder.encode(profile), as: UTF8.self)
    }

    func profile(from text: String) throws -> Profile {
        return try JSONDecoder().decode(Profile.self, from: Data(text.utf8))
    }

    func describe(_ profile: Profile) -> String {
        let age = profile.age ?? -1
        let nickname = profile.nickname ?? "none"
        let score = profile.score ?? -2.5
        let verified = profile.verified.map { $0 ? "yes" : "no" } ?? "unknown"
        return "\(profile.name) \(age) \(nickname) \(score) \(verified) \(profile.level)"
    }
}
