enum Look { case plain, bold }

struct Table {
    static let kinds: Set = ["a", "b"]
    static let looks: Set = [Look.plain, .bold, .plain]
    static let names: Array = ["x", "y"]
    static let sizes: Dictionary = ["one": 1, "two": 2]
    static let pair: Pair = Pair(1, "z")
    static let deep: [Set] = [[1, 2], [3]]
    static let part: Dictionary<String, _> = ["k": 2.5]
    let own: Set = [1, 2, 3, 3]
    var other: Pair = Pair("l", Look.bold)
}
