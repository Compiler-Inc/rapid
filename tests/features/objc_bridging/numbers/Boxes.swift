import Foundation

struct Sample {
    var small: Int8
    var wide: UInt64
    var ratio: Double
    var on: Bool

    var boxes: [NSNumber] {
        return [
            NSNumber(value: small),
            NSNumber(value: wide),
            NSNumber(value: ratio),
            NSNumber(value: on),
        ]
    }

    var bridged: [Any] {
        return [small as NSNumber, wide as NSNumber, ratio as NSNumber, on as NSNumber]
    }
}
