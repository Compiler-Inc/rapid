import Foundation

func find(_ word: String, in text: String) -> Bool { text.range(of: word) != nil }

func findAnyCase(_ word: String, in text: String) -> Bool { text.range(of: word, options: .caseInsensitive) != nil }

func both() -> NSString.CompareOptions { [.caseInsensitive, .backwards] }

func raw(_ options: NSString.CompareOptions) -> UInt { options.rawValue }

func swap(_ text: String) -> String { text.replacingOccurrences(of: "a", with: "b") }

func made(_ bits: UInt) -> NSString.CompareOptions { NSString.CompareOptions(rawValue: bits) }

struct Search {
    var word: String
    var options: NSString.CompareOptions = [.literal]

    mutating func loosen() { options.insert(.caseInsensitive) }
    func runs(_ text: String) -> Bool { text.range(of: word, options: options) != nil }
}
