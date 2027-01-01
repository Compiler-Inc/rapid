final class Log {
    private var all: [Reading] = []
    func add(_ x: Int32, _ y: Double) { all.append(make_reading(x, y)) }
    var total: Double { sum(all, Int32(all.count)) }
    var last: Reading? { all.last }
}
