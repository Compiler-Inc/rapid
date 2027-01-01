class Media {
    let title: String

    init(title: String) {
        self.title = title
    }
}

final class Song: Media {
    let seconds: Int
    let artist: String

    init(title: String, artist: String, seconds: Int) {
        self.artist = artist
        self.seconds = seconds
        super.init(title: title)
    }
}

final class Movie: Media {
    let rating: Double

    init(title: String, rating: Double) {
        self.rating = rating
        super.init(title: title)
    }
}
