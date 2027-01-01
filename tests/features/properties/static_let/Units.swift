struct Unit {
    let symbol: String
    let factor: Double

    static let gram = Unit(symbol: "g", factor: 1)
    static let kilo = Unit(symbol: "kg", factor: 1000)
    static let all = [gram, kilo, Unit(symbol: "mg", factor: 0.001)]
    static let longest: Int = {
        var best = 0
        for unit in all where unit.symbol.count > best {
            best = unit.symbol.count
        }
        return best
    }()
}

let defaultUnit = Unit.kilo
let precision: Int8 = -4
