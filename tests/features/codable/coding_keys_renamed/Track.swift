struct Track: Codable {
    let id: Int
    var title: String
    var seconds: Double
    var plays: Int32
    var isLoaded = false

    enum CodingKeys: String, CodingKey {
        case id = "track_id"
        case title
        case seconds = "duration_seconds"
        case plays = "play-count"
    }
}
