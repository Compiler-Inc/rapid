struct Week {
    var hours: [Int]
    var scale: Double

    subscript(day: Int) -> Int {
        return hours[day]
    }

    subscript(scaled day: Int) -> Double {
        return Double(hours[day]) * scale
    }

    subscript(name: String) -> Int? {
        switch name {
        case "mon": return hours[0]
        case "sun": return hours[6]
        default: return nil
        }
    }
}
