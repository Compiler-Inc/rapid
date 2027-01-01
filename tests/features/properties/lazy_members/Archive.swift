final class Trace {
    var steps: [String] = []

    func note(_ step: String) -> Int {
        steps.append(step)
        return steps.count
    }
}

final class Archive {
    let trace: Trace
    var base: Int

    lazy var index: Int = trace.note("index") * 100 + base
    lazy var names: [String] = {
        _ = self.trace.note("names")
        return ["n\(self.base)", "tail"]
    }()

    init(trace: Trace, base: Int) {
        self.trace = trace
        self.base = base
    }
}
