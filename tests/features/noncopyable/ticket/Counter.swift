func inspect(_ ticket: borrowing Ticket) -> Int {
    return ticket.describe().count + ticket.number
}

func tear(_ ticket: consuming Ticket) {
    print("tearing \(ticket.number)")
    _ = consume ticket
    print("torn")
}

func upgrade(_ ticket: consuming Ticket) -> Ticket {
    ticket.stamp(times: 50)
    return ticket
}

func stampTwice(_ ticket: inout Ticket) {
    ticket.stamp(times: 3)
    ticket.stamp(times: 4)
}

func visit(number: Int, keep: Bool) -> Int {
    var ticket = Ticket(number: number)
    stampTwice(&ticket)
    print(ticket.describe(), inspect(ticket))
    if keep {
        let better = upgrade(ticket)
        print(better.describe())
        return better.redeem()
    } else {
        tear(ticket)
        return -1
    }
}
