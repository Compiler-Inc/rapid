enum Number {
    case value(Int)
    case low
    case high
    case lost
}

enum Real {
    case value(Double)
    case none
    case endless
}

enum Small {
    case value(Int8)
    case first
    case second
    case third
}

enum Text {
    case value(String)
    case blank
    case secret
    case broken
}

enum Choice {
    case value(Bool)
    case later
    case never
    case unasked
}

enum List {
    case value([Int])
    case unknown
    case hidden
}
