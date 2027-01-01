public enum Tag: Equatable {
    case alpha
}

public enum Packet: Equatable {
    case raw(Int)
}

public func picked() -> String {
    "alpha-picked"
}

public func shared() -> String {
    "alpha-shared"
}
