enum Status: String, Codable {
    case open
    case inProgress = "in_progress"
    case closed = "done"
}

enum Priority: Int, Codable {
    case low = 10
    case normal = 20
    case high = -5
}

struct Ticket: Codable {
    let number: Int
    var status: Status
    var priority: Priority
    var previous: Status?
}
