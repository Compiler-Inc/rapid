class Media {
    let title: String
    var plays = 0

    init(title: String, plays: Int = 2) {
        self.title = title
        self.plays = plays
    }

    init(_ number: Int) {
        title = "number"
        plays = number
    }
}
