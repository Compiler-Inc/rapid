enum Shade: Int {
    case dark = 3
    case light = 90

    static subscript(name: String) -> Shade? {
        switch name {
        case "dark": return .dark
        case "light": return .light
        default: return nil
        }
    }
}

final class Palette {
    private var names: [String: Int32] = [:]
    var misses = 0

    subscript(name: String, default fallback: Int32 = -1) -> Int32 {
        get {
            if let value = names[name] {
                return value
            }
            misses += 1
            return fallback
        }
        set {
            names[name] = newValue
        }
    }
}
