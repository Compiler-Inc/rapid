struct Ticket {
    enum Kind: String {
        case bug, feature, chore
    }

    enum State {
        case open
        case assigned(to: String)
        case closed(after: Int, reason: Reason)

        enum Reason {
            case fixed, duplicate
        }
    }

    var id: Int16
    var kind: Kind
    var state: State = .open
    var points: Double

    mutating func close(after days: Int, _ reason: State.Reason) {
        state = .closed(after: days, reason: reason)
    }
}
