actor Counter {
    private var step: Int8
    private(set) var total: Int
    private var names: [String] = []
    var ratio: Double = 0.5

    init(step: Int8, total: Int = 100) {
        self.step = step
        self.total = total
    }

    func advance(_ name: String) -> Int {
        total += Int(step)
        names.append(name)
        return total
    }

    func reverse() {
        step = -step
        ratio *= 3
    }

    func summary() -> String {
        return "\(step) \(total) \(names) \(ratio)"
    }
}
