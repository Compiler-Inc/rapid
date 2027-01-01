final class Song: Media {
    let seconds: Int

    init(seconds: Int) {
        self.seconds = seconds
        super.init(seconds + 1)
    }
}

enum Shelf {
    final class Movie: Media {
        let stars: Double

        init(stars: Double) {
            self.stars = stars
            super.init(title: "movie")
        }
    }
}
