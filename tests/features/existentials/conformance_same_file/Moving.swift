struct Box {
    var a: Int
    var b: Int
    var c: Int
    var d: Int
    var e: Int
}

protocol Moving {
    mutating func step(by distance: Int)
    func position() -> Int
    func scaled(_ factor: Double, _ exact: Bool) -> Double
    func named(_ prefix: String, _ count: Int) -> String
    func boxed(_ box: Box, _ last: Int) -> Int
}

struct Walker: Moving {
    var place: Int
    var weight: Double

    mutating func step(by distance: Int) {
        place += distance
    }
    func position() -> Int {
        return place
    }
    func scaled(_ factor: Double, _ exact: Bool) -> Double {
        if exact { return weight * factor }
        return weight
    }
    func named(_ prefix: String, _ count: Int) -> String {
        return prefix
    }
    func boxed(_ box: Box, _ last: Int) -> Int {
        return box.a + box.e * last + place
    }
}
