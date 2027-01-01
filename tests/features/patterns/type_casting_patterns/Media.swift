class Media {
    let title: String
    init(title: String) { self.title = title }
}

final class Song: Media {
    let seconds: Int
    init(title: String, seconds: Int) {
        self.seconds = seconds
        super.init(title: title)
    }
}

class Film: Media {
    let rating: Double
    init(title: String, rating: Double) {
        self.rating = rating
        super.init(title: title)
    }
}

final class ShortFilm: Film {
    let festival: String? = "spring"
}

func describe(_ media: Media) -> String {
    switch media {
    case let song as Song where song.seconds > 600:
        return "long song \(song.title)"
    case let song as Song:
        return "song \(song.title) \(song.seconds)"
    case is ShortFilm:
        return "short \(media.title)"
    case let film as Film:
        return "film \(film.title) \(film.rating)"
    default:
        return "media \(media.title)"
    }
}
