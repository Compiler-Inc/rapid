import Foundation

/// In language mode 6 a switch over an enum of a library that may grow needs `@unknown default`.
func text(_ style: DateFormatter.Style) -> String {
    switch style {
    case .none: return "none"
    case .short: return "short"
    case .medium: return "medium"
    case .long: return "long"
    case .full: return "full"
    @unknown default: return "new"
    }
}

func order(_ result: ComparisonResult) -> Int {
    switch result {
    case .orderedAscending: return -1
    case .orderedSame: return 0
    case .orderedDescending: return 1
    }
}
