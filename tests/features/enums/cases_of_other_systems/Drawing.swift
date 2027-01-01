public enum Drawing: Int {
    case layer
    @available(iOS, unavailable)
    case desktop
    @available(macOS, unavailable, message: "not here, but introduced elsewhere")
    case pocket
    case window
    @available(macOS, introduced: 99)
    case tomorrow
    @available(iOS, introduced: 99)
    case elsewhere
    @available(macOS, deprecated: 12, message: "obsoleted soon")
    case old
}

enum Name: String {
    case first
    @available(macOS, unavailable)
    case hidden
    @available(iOS, unavailable)
    case last = "end"
}

enum Side {
    case left
    @available(iOS, unavailable)
    case right
}

enum Load: Hashable {
    case empty
    @available(watchOS, unavailable)
    case full(Int)
}

func side(_ s: Side) -> Bool { s == .right }
