protocol Lamp {
    associatedtype Glow: Equatable
    var glow: Glow { get }
    func brighter() -> Self
}

struct Candle<Wax: Hashable>: Lamp {
    var wax: Wax
    var glow: [Wax] { [wax] }
    func brighter() -> Candle { self }
}

struct Bulb<Wax: Hashable>: Lamp {
    var wax: Wax, watts = 40
    var glow: Int { watts }
    func brighter() -> Bulb { Bulb(wax: wax, watts: watts * 2) }
}

struct Laser: Lamp {
    var glow: String { "beam" }
    func brighter() -> Laser { self }
}

// Which type stands behind the result is known when the program runs.
func newest<Wax: Hashable>(_ wax: Wax) -> some Lamp {
    if #available(macOS 26.1, iOS 26.1, *) { return Bulb(wax: wax) }
    return Candle(wax: wax)
}

func future(_ wax: String) -> some Lamp {
    if #available(macOS 998, iOS 998, *) {
        return Laser()
    }
    if #available(macOS 997.5, iOS 997.5, *) {
        let text = wax + "!"
        return Bulb(wax: text, watts: 1)
    }
    guard !wax.isEmpty else { return Candle(wax: "none") }
    return Candle(wax: wax)
}

struct Room {
    var name: String
    var lamp: some Lamp {
        if #available(macOS 998, iOS 998, *), #available(macOS 999, iOS 999, *) { return Laser() }
        return Bulb(wax: name)
    }
    static subscript(count: Int) -> some Lamp {
        if #available(macOS 998, iOS 998, *) { return Candle(wax: count) } else { return Bulb(wax: count, watts: count) }
    }
}
