extension Song {
    enum Length {
        case short, long
    }

    var length: Length {
        return seconds < 200 ? .short : .long
    }

    mutating func rate(_ amount: Int8) {
        rating += amount
    }

    func extended(by extra: Int) -> Song {
        var copy = self
        copy.seconds += extra
        copy.rate(-7)
        return copy
    }

    subscript(position: Int) -> Bool {
        return position >= 0 && position < seconds
    }
}
