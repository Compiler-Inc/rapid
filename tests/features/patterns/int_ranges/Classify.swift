func kind(_ letter: Character) -> Int {
    switch letter {
    case "a", "e", "i", "o", "u":
        return 1
    case "a"..."z":
        return 2
    case "0"..."9":
        return 3
    default:
        return -4
    }
}

func wind(_ speed: Double) -> String {
    switch speed {
    case 0..<0.5: return "calm"
    case 0.5..<8.0: return "breeze"
    case 8.0...: return "gale"
    default: return "broken sensor"
    }
}

func describe(_ code: Int8) -> String {
    switch code {
    case -128 ... -1: return "negative " + band(Int(code))
    case 0...9: return "digit " + band(Int(code))
    default: return "\(code)" + suffix(Int(code))
    }
}
