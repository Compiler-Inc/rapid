struct Playlist {
    var title: String
    var tracks: [String]
    var lengths: [Int32]

    mutating func add(_ track: String, length: Int32) {
        tracks.append(track)
        lengths.append(length)
    }

    mutating func removeFirst() -> String {
        lengths.removeFirst()
        return tracks.removeFirst()
    }

    var total: Int {
        var sum = 0
        for length in lengths {
            sum += Int(length)
        }
        return sum
    }
}
