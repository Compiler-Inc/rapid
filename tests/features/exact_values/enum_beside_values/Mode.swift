enum Mode {
    case slow
    case fast
    case off
}

struct State {
    var mode: Mode
    var armed: Bool
    var limit: Int?
    var urgent: Bool
}
