struct Parcel {
    var grams: Int
    var express: Bool
    var zone: Int8
    var note: String?
}

func cost(_ parcel: Parcel) -> Int {
    switch parcel.grams {
    case let g where g <= 0:
        return -1
    case let g where g < 500 && !parcel.express:
        return 300
    case let g where g < 500:
        return 300 + g
    case let g where parcel.zone > 3:
        return g * Int(parcel.zone)
    case let g:
        return g / 2
    }
}

func line(_ a: Int, _ b: Int) -> String {
    switch (a, b) {
    case let (x, y) where x == y: return "equal \(x)"
    case let (x, y) where x == -y: return "opposite \(x)"
    case (let x, _) where x > 100: return "large first \(x)"
    default: return "other"
    }
}
