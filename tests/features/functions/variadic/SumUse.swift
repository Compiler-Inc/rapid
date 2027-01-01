func sums() -> [Int] {
    return [sum(), sum(8), sum(1, 20, 300), sum(4, -9, scale: 100), sum(scale: 5)]
}

func words() -> [String] {
    return [
        joined("sand", end: true),
        joined("sand", "salt", end: false),
        joined("", "a", "", "the longest word of them all", end: true),
    ]
}

func route(looping: Bool) -> Route {
    return looping ? Route("north", "east", "north") : Route()
}
