import Foundation

struct Stamp {
    private let formatter: DateFormatter

    init(format: String, offsetHours: Int = 0) {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.calendar = Calendar(identifier: .gregorian)
        formatter.timeZone = TimeZone(secondsFromGMT: offsetHours * 3600)
        formatter.dateFormat = format
        self.formatter = formatter
    }

    func text(_ date: Date) -> String {
        return formatter.string(from: date)
    }

    func date(_ text: String) -> Date? {
        return formatter.date(from: text)
    }
}
