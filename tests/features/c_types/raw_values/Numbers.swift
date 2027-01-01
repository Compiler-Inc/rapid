import Foundation

func order(_ number: Int) -> ComparisonResult? {
    ComparisonResult(rawValue: number)
}

func number(of order: ComparisonResult) -> Int {
    order.rawValue
}

func style(_ number: UInt) -> DateFormatter.Style? {
    DateFormatter.Style(rawValue: number)
}

func number(of style: DateFormatter.Style) -> UInt {
    style.rawValue
}

func options(_ number: UInt) -> NSString.CompareOptions {
    NSString.CompareOptions(rawValue: number)
}

func word(for order: ComparisonResult) -> String {
    switch order {
    case .orderedAscending: return "up"
    case .orderedSame: return "same"
    case .orderedDescending: return "down"
    }
}

func word(for style: DateFormatter.Style) -> String {
    switch style {
    case .none: return "none"
    case .short: return "short"
    case .full: return "full"
    case .medium, .long: return "between"
    @unknown default: return "no case"
    }
}

func isFull(_ style: DateFormatter.Style) -> Bool {
    if case .full = style { return true }
    return false
}

func first(_ values: [Int]) -> ComparisonResult {
    values.isEmpty ? .orderedSame : .orderedDescending
}
