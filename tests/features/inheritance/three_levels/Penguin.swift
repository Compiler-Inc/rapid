class Penguin: Bird {
    var colony: String
    var swims: Bool = true

    init(colony: String) {
        self.colony = colony
        super.init(wingspan: 25)
    }

    override func move() -> String {
        return swims ? "swims near \(colony)" : super.move()
    }

    override func eat(_ amount: Double) {
        super.eat(amount * 2)
        wingspan += 1
    }

    override func glide() -> Int { -super.glide() }
}

func feed(_ creature: Creature, times: Int) -> String {
    for _ in 0..<times {
        creature.eat(1.5)
    }
    return creature.card()
}

func glideLength(_ bird: Bird) -> Int {
    return bird.glide() + 1000
}
