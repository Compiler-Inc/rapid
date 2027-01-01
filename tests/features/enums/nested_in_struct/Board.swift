func line(_ ticket: Ticket) -> String {
    let head = "#\(ticket.id) \(ticket.kind.rawValue) \(ticket.points)"
    switch ticket.state {
    case .open:
        return head + " open"
    case .assigned(let name):
        return head + " assigned " + name
    case .closed(let days, .fixed):
        return head + " fixed \(days)"
    case .closed(let days, .duplicate):
        return head + " duplicate \(days)"
    }
}

func assign(_ ticket: Ticket, to name: String) -> Ticket {
    var result = ticket
    result.state = .assigned(to: name)
    result.points += 0.5
    return result
}

func count(_ kind: Ticket.Kind, in tickets: [Ticket]) -> Int {
    var total = 0
    for ticket in tickets where ticket.kind == kind {
        total += 1
    }
    return total
}
