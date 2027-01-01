struct Reading: Codable {
    var station: String
    var value: Int
    var tags: [String]
    var detail: Detail

    struct Detail: Codable {
        var depth: Double
    }
}
