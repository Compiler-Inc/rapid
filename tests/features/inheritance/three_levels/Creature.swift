class Creature {
    let legs: Int8
    var energy: Double

    init(legs: Int8, energy: Double) {
        self.legs = legs
        self.energy = energy
    }

    func sound() -> String { "..." }
    func move() -> String { "moves on \(legs)" }
    func eat(_ amount: Double) { energy += amount }
    func card() -> String { "\(sound()) \(move()) \(energy)" }
}

class Bird: Creature {
    var wingspan: Int

    init(wingspan: Int) {
        self.wingspan = wingspan
        super.init(legs: 2, energy: 10)
    }

    override func sound() -> String { "tweet" }
    override func move() -> String { "flies \(wingspan)" }
    func glide() -> Int { wingspan * 3 }
}
