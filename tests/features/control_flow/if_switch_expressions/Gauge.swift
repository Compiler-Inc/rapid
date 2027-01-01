struct Gauge {
    var value: Int

    var summary: String {
        let current = level(for: value)
        let mark: String? = if current == .high { "!" } else { nil }
        let text = switch (current, value % 2 == 0) {
        case (.low, true): "even low"
        case (.low, false): "odd low"
        case (let other, _): label(other)
        }
        return text + (mark ?? "")
    }

    var clamped: Int {
        switch value {
        case ..<0: 0
        case 0...500: value
        default: 500
        }
    }

    mutating func step() {
        value = if value < 0 { -value } else { value * 11 }
    }
}
