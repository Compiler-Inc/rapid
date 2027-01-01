struct Song {
    var title: String
    var seconds: Int
    var rating: Int8
}

extension Song {
    static let silence = Song(title: "silence", seconds: 273, rating: -1)

    init(title: String, minutes: Int) {
        self.init(title: title, seconds: minutes * 60, rating: 50)
    }

    var clock: String {
        let rest = seconds % 60
        return "\(seconds / 60):\(rest < 10 ? "0" : "")\(rest)"
    }
}
