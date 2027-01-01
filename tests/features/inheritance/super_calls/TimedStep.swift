class TimedStep: Step {
    var seconds: Double

    init(name: String, seconds: Double) {
        self.seconds = seconds
        super.init(name: name + "-timed")
        print("init timed \(self.name) \(seconds)")
    }

    override func start(_ log: inout [String]) {
        log.append("before \(runs)")
        super.start(&log)
        super.start(&log)
        log.append("after \(runs)")
        seconds += 0.25
    }

    override func cost(of units: Int) -> Int {
        return super.cost(of: units + 1) - 3
    }

    override func note() -> String {
        return "[" + super.note() + " \(seconds)]"
    }
}

func execute(_ step: Step) -> [String] {
    var log: [String] = []
    step.start(&log)
    log.append(step.note())
    log.append("\(step.cost(of: 10))")
    return log
}
