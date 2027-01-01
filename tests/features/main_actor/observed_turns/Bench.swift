struct Bench: Sendable, Hashable, Identifiable {
    struct Seat: Sendable, Hashable, Identifiable {
        let id: String
        let guest: String?
        let count: Int
    }

    let id: String
    let isClosed: Bool
    let seats: [Seat]

    func setting(_ count: Int, ofSeat seatID: String) -> Bench {
        var changed: [Seat] = []
        for seat in seats {
            changed.append(seat.id == seatID ? Seat(id: seat.id, guest: seat.guest, count: count) : seat)
        }
        return Bench(id: id, isClosed: isClosed, seats: changed)
    }

    func removing(_ seatID: String) -> Bench {
        Bench(id: id, isClosed: isClosed, seats: seats.filter { $0.id != seatID })
    }
}

actor Office {
    private var bench: Bench?
    private(set) var visits = 0

    func current() -> Bench? {
        visits += 1
        return bench
    }

    func store(_ new: Bench?) {
        visits += 1
        bench = new
    }
}

struct Clerk: Sendable {
    struct Lost: Error {}

    let office: Office

    @MainActor
    init(_ scope: Scope) {
        office = Office()
    }

    @concurrent
    func active() async throws -> Bench? {
        await office.current()
    }

    @concurrent
    func open(guest: String, count: Int) async throws -> Bench {
        if count < 0 {
            throw Fault(text: "count \(count)")
        }
        let bench = Bench(id: "b1", isClosed: false, seats: [Bench.Seat(id: "s/1", guest: "x/\(guest)", count: count)])
        await office.store(bench)
        return bench
    }

    @concurrent
    func change(_ count: Int, ofSeat seatID: String, on benchID: String) async throws -> Bench {
        guard let bench = await office.current(), bench.id == benchID else {
            throw Lost()
        }
        let changed = count == 0 ? bench.removing(seatID) : bench.setting(count, ofSeat: seatID)
        await office.store(changed)
        return changed
    }
}
