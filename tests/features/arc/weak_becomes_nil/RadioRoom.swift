struct RadioRoom {
    var radios: [Radio]
    weak var favorite: Station?

    mutating func tune(to station: Station?) {
        for radio in radios {
            radio.station = station
        }
        favorite = station
    }

    func listen() -> [String] {
        var lines: [String] = []
        for radio in radios {
            lines.append(radio.play())
        }
        lines.append(favorite?.name ?? "no favorite")
        return lines
    }
}
