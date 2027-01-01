@MainActor var made = 0

@MainActor func nextNumber() -> Int {
    made += 1
    return made
}

func plain(_ n: Int) -> Int { n * 10 }

@MainActor class Lamp {
    let number = nextNumber()
    var name = String(repeating: "l", count: 3)

    func light() -> String { "\(name)\(number)" }
}

@MainActor final class Tall: Lamp {
    var height = plain(4)
    var words: [String] = ["a", "b"]

    override func light() -> String { super.light() + " \(height) \(words.count)" }
}

@MainActor struct Room {
    let lamp = Lamp()
    var width: Int
    var depth = plain(2)

    var text: String { "\(lamp.light()) \(width) \(depth)" }
}

final class Plain {
    var n = 0
}

@MainActor struct Shelf {
    var plain: Plain
    var note = "none"
}
