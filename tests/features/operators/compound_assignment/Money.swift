struct Money {
    var cents: Int
    var edits: Int8 = 0

    static func += (left: inout Money, right: Money) {
        left.cents += right.cents
        left.edits += 1
    }

    static func -= (left: inout Money, right: Int) {
        left.cents -= right
        left.edits += 10
    }

    static func *= (left: inout Money, factor: Int) {
        left.cents *= factor
        left.edits = -left.edits
    }
}
