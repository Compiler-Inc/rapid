postfix operator °
prefix operator √

struct Angle {
    var degrees: Double

    static prefix func - (angle: Angle) -> Angle {
        return Angle(degrees: -angle.degrees)
    }

    static prefix func ! (angle: Angle) -> Angle {
        return Angle(degrees: angle.degrees + 180)
    }

    static postfix func ° (angle: Angle) -> String {
        return "\(angle.degrees) deg"
    }
}

postfix func ° (value: Double) -> Angle {
    return Angle(degrees: value)
}

prefix func √ (value: Double) -> Double {
    return value.squareRoot()
}
