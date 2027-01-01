enum Event {
    case tick
    case key(UInt8)
    case move(Double, Double)
    case message(String)
    case batch([Int])
    case resize(Int32, Bool, Int)
    case stop
}

func makeEvents() -> [Event] {
    return [
        .key(201),
        .move(-1.5, 640.25),
        .tick,
        .message("saved"),
        .batch([3, -6, 9]),
        .resize(-800, true, 1 << 40),
        .stop,
        .message(""),
    ]
}
