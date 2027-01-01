struct Refused: Error { let reason: String }

// What cannot be copied and is complete when its init gives up ends with its deinit, whatever its fields are.
struct Ticket: ~Copyable {
    var number: Int

    init(_ number: Int) throws {
        self.number = number
        if number == 3 { throw Refused(reason: "three") }
        print("ticket \(number) made")
    }

    deinit { print("ticket \(number) gone") }
}

struct Seat: ~Copyable {
    var row: Int

    init?(row: Int) {
        self.row = row
        if row > 9 { return nil }
    }

    deinit { print("seat \(row) gone") }
}

struct Counter: ~Copyable {
    var count = 4

    init(fails: Bool) throws(Refused) {
        if fails { throw Refused(reason: "counter") }
        count += 1
    }

    deinit { print("counter at \(count)") }
}
