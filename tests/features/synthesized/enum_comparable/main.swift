let tickets: [Ticket] = [
    .blocked, .outage(minutes: 12.5), .task(.high, days: 2), .idea("zebra crossing"),
    .task(.low, days: 30), .task(.high, days: -1), .outage(minutes: 3), .idea("awning"),
]
for ticket in ordered(tickets) {
    print(text(ticket))
}
print(atLeast(.normal, [.low, .high, .normal, .low, .high]))
print(Priority.low < .high, Priority.high < .normal, max(Priority.low, .normal) == .normal)
print(Ticket.idea("z") < .task(.low, days: 0), Ticket.blocked <= .blocked)
if let top = tickets.max(), let bottom = tickets.min() {
    print(text(top), "/", text(bottom))
}
