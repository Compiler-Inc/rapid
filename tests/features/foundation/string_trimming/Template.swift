import Foundation

struct Template {
    var source: String

    func filled(name: String, count: Int) -> String {
        return source
            .replacingOccurrences(of: "{name}", with: name)
            .replacingOccurrences(of: "{count}", with: String(count))
    }

    func masked() -> String {
        return source.replacingOccurrences(of: "[0-9]+", with: "#", options: .regularExpression)
    }

    func firstBrace() -> Int? {
        guard let range = source.range(of: "{") else { return nil }
        return source.distance(from: source.startIndex, to: range.lowerBound)
    }
}
