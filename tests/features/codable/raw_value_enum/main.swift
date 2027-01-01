var item = Ticket(number: 55, status: .open, priority: .normal, previous: nil)
for _ in 0..<4 {
    print(try ticketText(item))
    item = advanced(item)
}
if let read = ticket(from: #"{"number":8,"status":"in_progress","priority":-5,"previous":"done"}"#) {
    print(read.number, read.status, read.priority, read.priority.rawValue, read.previous?.rawValue ?? "none")
}
print(ticket(from: #"{"number":8,"status":"closed","priority":10}"#) == nil)
print(ticket(from: #"{"number":8,"status":"done","priority":11}"#) == nil)
