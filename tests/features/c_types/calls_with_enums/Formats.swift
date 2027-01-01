import Foundation

final class Formats: NSObject {
    let dates = DateFormatter()
    let numbers = NumberFormatter()
    private(set) var policy: URLRequest.CachePolicy = .useProtocolCachePolicy
    var order: ComparisonResult?

    override init() {
        super.init()
        dates.locale = Locale(identifier: "en_US_POSIX")
        dates.timeZone = TimeZone(secondsFromGMT: 0)
        dates.dateStyle = .long
        dates.timeStyle = .none
        numbers.locale = Locale(identifier: "en_US_POSIX")
        numbers.numberStyle = .percent
        numbers.roundingMode = .down
    }

    var styles: (DateFormatter.Style, NumberFormatter.Style) { (dates.dateStyle, numbers.numberStyle) }

    func use(_ style: DateFormatter.Style, _ policy: URLRequest.CachePolicy = .reloadIgnoringLocalCacheData) -> URLRequest.CachePolicy {
        dates.dateStyle = style
        defer { self.policy = policy }
        return self.policy
    }
}

func file(_ directory: FileManager.SearchPathDirectory, in domain: FileManager.SearchPathDomainMask) -> String {
    FileManager.default.urls(for: directory, in: domain).first?.lastPathComponent ?? "none"
}

func compare(_ a: String, _ b: String, _ options: String.CompareOptions = []) -> ComparisonResult {
    (a as NSString).compare(b, options: options)
}

func sort(_ words: [String]) -> [String] {
    (words as NSArray).sortedArray { a, b in
        let order = (a as! String).compare(b as! String)
        return order == .orderedAscending ? .orderedDescending : order == .orderedSame ? .orderedSame : .orderedAscending
    } as! [String]
}
