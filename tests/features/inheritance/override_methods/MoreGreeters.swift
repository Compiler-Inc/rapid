final class PatientGreeter: Greeter {
    override func repeatCount() -> Int {
        return 3
    }

    func pause() -> Int {
        return -20
    }
}

func perform(_ greeter: Greeter, for name: String) -> String {
    return "\(greeter.run(for: name)) \(greeter.repeatCount()) \(greeter.volume(2.5))"
}

func makeGreeter(loud: Bool) -> Greeter {
    if loud {
        return LoudGreeter()
    }
    return PatientGreeter()
}
