struct Weight {
    static let heavy = Weight(amount: 12.5, unit: .kilo)
    static let feather = Weight(amount: 3, unit: Unit.all[2])

    var amount: Double
    var unit: Unit = defaultUnit

    var grams: Double {
        return amount * unit.factor
    }
}

func unit(named symbol: String) -> Unit? {
    for unit in Unit.all where unit.symbol == symbol {
        return unit
    }
    return nil
}
