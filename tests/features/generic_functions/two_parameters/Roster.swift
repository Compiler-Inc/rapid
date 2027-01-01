struct Seat {
    var row: Int8
    var price: Double
}

func seatLines(names: [String], seats: [Seat]) -> [String] {
    var lines: [String] = []
    for (name, seat) in joined(names, seats) {
        lines.append("\(name) row \(seat.row) for \(seat.price)")
    }
    return lines
}

func flip(_ seat: Seat, _ taken: Bool) -> String {
    let (flag, back) = swapped(seat, taken)
    return "\(flag) \(back.row) \(back.price)"
}
