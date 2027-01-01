struct Ticket {
    var code: String
    var count: Int
}

enum State {
    case ready(Ticket)
    case closed
}
