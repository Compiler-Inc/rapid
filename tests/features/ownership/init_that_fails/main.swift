for number in 2...3 {
    do {
        let ticket = try Ticket(number)
        print("got", ticket.number)
    } catch {
        print("error", error)
    }
}

for row in [1, 10] {
    if let seat = Seat(row: row) { print("sits in", seat.row) } else { print("no seat") }
}

for fails in [true, false] {
    do throws(Refused) {
        let counter = try Counter(fails: fails)
        print("count", counter.count)
    } catch {
        print("refused:", error.reason)
    }
}
