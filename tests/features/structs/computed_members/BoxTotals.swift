struct BoxPair {
    var first: Box
    var second: Box

    var totalArea: Double { first.area + second.area }

    var larger: Box {
        return first.area >= second.area ? first : second
    }
}

func titles(_ pair: BoxPair) -> [String] {
    return [pair.first.title, pair.second.title, pair.larger.turned.title]
}
