struct Race {
    var length: Distance
    var runners: Int

    static let standard = Race(length: .laps(25), runners: 12)

    var category: String {
        if length.meters < Distance.lap.meters {
            return Distance.names[0]
        }
        if length.meters < Distance.marathon.meters {
            return Distance.names[1]
        }
        return Distance.names[2]
    }
}

func category(of distance: Distance) -> String {
    return Race(length: distance, runners: 2).category
}
