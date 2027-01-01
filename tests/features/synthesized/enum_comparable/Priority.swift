enum Priority: Comparable {
    case low
    case normal
    case high
}

enum Ticket: Comparable {
    case idea(String)
    case task(Priority, days: Int)
    case outage(minutes: Double)
    case blocked
}
