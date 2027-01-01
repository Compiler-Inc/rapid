import Foundation

func ticketText(_ ticket: Ticket) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    return String(decoding: try encoder.encode(ticket), as: UTF8.self)
}

func ticket(from text: String) -> Ticket? {
    return try? JSONDecoder().decode(Ticket.self, from: Data(text.utf8))
}

func advanced(_ ticket: Ticket) -> Ticket {
    var next = ticket
    next.previous = ticket.status
    switch ticket.status {
    case .open:
        next.status = .inProgress
        next.priority = .high
    case .inProgress:
        next.status = .closed
        next.priority = .low
    case .closed:
        next.status = .open
        next.priority = .normal
    }
    return next
}
