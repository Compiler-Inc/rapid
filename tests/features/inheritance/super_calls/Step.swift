class Step {
    let name: String
    var runs = 0

    init(name: String) {
        self.name = name
        print("init step \(name)")
    }

    func start(_ log: inout [String]) {
        runs += 1
        log.append("start \(name)")
    }

    func cost(of units: Int) -> Int {
        return units * 7
    }

    func note() -> String {
        return "<\(name) \(runs)>"
    }
}
