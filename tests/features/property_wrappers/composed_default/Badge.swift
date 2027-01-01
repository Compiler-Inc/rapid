struct Badge {
    var number: Int8 = 17
    @Counting @Clipped(limit: 6) var name: String = "untitled"
    @Counting var points: Double = -0.5

    init() {}

    init(number: Int8, name: String) {
        self.number = number
        self.name = name
    }

    var nameWrites: Int { _name.writes }
    var pointWrites: Int { _points.writes }
}

func printed(_ badge: Badge) -> String {
    return "\(badge.number) '\(badge.name)' \(badge.points) \(badge.nameWrites) \(badge.pointWrites)"
}
