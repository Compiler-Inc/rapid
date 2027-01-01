func ordered(_ tickets: [Ticket]) -> [Ticket] {
    return tickets.sorted()
}

func atLeast(_ floor: Priority, _ priorities: [Priority]) -> Int {
    return priorities.filter { $0 >= floor }.count
}

func text(_ ticket: Ticket) -> String {
    switch ticket {
    case .idea(let title):
        return "idea \(title)"
    case .task(let priority, let days):
        return "task \(priority == .high ? "high" : "other") \(days)"
    case .outage(let minutes):
        return "outage \(minutes)"
    case .blocked:
        return "blocked"
    }
}
