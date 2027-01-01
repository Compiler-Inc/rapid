class Dial {
    var level: Int = 5
    var name: String = "dial" {
        didSet { print("base name \(oldValue) -> \(name)") }
    }

    func turn(by steps: Int) {
        level += steps
    }
}
