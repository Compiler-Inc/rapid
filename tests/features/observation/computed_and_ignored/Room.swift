import Observation

@Observable
final class Lamp {
    var level: Int

    init(level: Int) {
        self.level = level
    }
}

@Observable
final class Room {
    var width = 4.5
    var depth = 2.0
    var lamp: Lamp?
    @ObservationIgnored var visits: Int8 = -3
    private(set) var log: [String] = []

    var area: Double { width * depth }

    var brightness: Int { (lamp?.level ?? 0) * 100 }

    func note(_ text: String) {
        visits += 1
        log.append(text)
    }
}
