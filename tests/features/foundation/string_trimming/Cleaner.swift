import Foundation

struct Cleaner {
    let punctuation = CharacterSet(charactersIn: "!?.,")

    func trimmed(_ text: String) -> String {
        return text.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    func bare(_ text: String) -> String {
        return text.trimmingCharacters(in: punctuation.union(.whitespaces))
    }

    func slug(_ text: String) -> String {
        let allowed = CharacterSet.alphanumerics
        return text.lowercased()
            .components(separatedBy: allowed.inverted)
            .filter { !$0.isEmpty }
            .joined(separator: "-")
    }
}
