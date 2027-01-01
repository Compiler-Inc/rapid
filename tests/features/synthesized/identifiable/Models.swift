struct Song: Identifiable {
    var rating: Int8
    let id: Int
    var title: String
}

struct Room: Identifiable {
    var floor: Int
    var door: String

    var id: String {
        return "\(floor)-\(door)"
    }
}

final class Session: Identifiable {
    let seconds: Double

    init(seconds: Double) {
        self.seconds = seconds
    }
}
