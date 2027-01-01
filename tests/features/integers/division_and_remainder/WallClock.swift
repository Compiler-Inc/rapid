struct WallClock {
    var minutes: Int

    var hour: Int { wrappedIndex(minutes, count: 1440) / 60 }
    var minute: Int { wrappedIndex(minutes, count: 60) }

    func adding(_ more: Int) -> WallClock {
        return WallClock(minutes: minutes + more)
    }
}

func unsignedParts(_ a: UInt32, _ b: UInt32) -> String {
    let result = a.quotientAndRemainder(dividingBy: b)
    return "\(result.quotient) \(result.remainder)"
}

func isMultiple(_ value: Int, _ base: Int) -> Bool {
    return value.isMultiple(of: base)
}
