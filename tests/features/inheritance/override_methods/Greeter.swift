class Greeter {
    func greet(_ name: String) -> String {
        return "hello \(name)"
    }

    func repeatCount() -> Int {
        return 1
    }

    func volume(_ base: Double) -> Double {
        return base
    }

    func run(for name: String) -> String {
        var text = ""
        for _ in 0..<repeatCount() {
            text += greet(name) + ";"
        }
        return text
    }
}

class LoudGreeter: Greeter {
    override func greet(_ name: String) -> String {
        return "HEY \(name)"
    }

    override func volume(_ base: Double) -> Double {
        return base * 4
    }
}
