func detail(_ media: Media) -> String {
    if let song = media as? Song {
        return "\(song.title) by \(song.artist) \(song.seconds)"
    }
    if let movie = media as? Movie {
        return "\(movie.title) rated \(movie.rating)"
    }
    return "\(media.title) unknown"
}

func countSongs(_ list: [Media]) -> Int {
    var count = 0
    for media in list where media is Song {
        count += 1
    }
    return count
}

func forcedLength(_ media: Media) -> Int {
    let song = media as! Song
    return song.seconds
}

func asMedia(_ song: Song) -> Media {
    return song as Media
}
