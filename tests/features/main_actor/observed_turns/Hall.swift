import Observation

extension Scope {
    var hall: Hall {
        object("hall", Hall.init)
    }
}

struct Pending {
    let benchID: String
    let note: String?
}

@Observable @MainActor
final class Hall {
    private enum Change {
        case count(Int, seatID: String)
        case removal(seatID: String)
    }

    private struct Edit {
        let id: Int
        let change: Change
    }

    private struct NoBench: Error {}

    private(set) var fault: Fault?
    private(set) var isBusy = false
    @ObservationIgnored var pending: Pending?
    private var server: Loading<Bench?> = .waiting
    private var edits: [Edit] = []
    @ObservationIgnored private var nextEdit = 0
    @ObservationIgnored private(set) var requests: [Int] = []
    @ObservationIgnored private(set) var commits: [Int] = []
    @ObservationIgnored private(set) var totals: [Int] = []
    @ObservationIgnored private var turns: [CheckedContinuation<Void, Never>] = []
    @ObservationIgnored private let clerk: Clerk

    init(scope: Scope) {
        clerk = Clerk(scope)
    }

    var drained: Bool { edits.isEmpty && turns.isEmpty }

    var state: Loading<Bench?> {
        switch server {
        case .waiting:
            return .waiting
        case .ready(let bench, let stale):
            return .ready(applying(to: bench), stale: stale)
        case .broken(let fault):
            return .broken(fault)
        }
    }

    var guests: Int {
        guard case .ready(let bench?, _) = state else {
            return 0
        }
        var count = 0
        for seat in bench.seats {
            count += seat.count
        }
        return count
    }

    func add(_ guest: String, count: Int = 1) async throws(Fault) {
        await takeTurn()
        defer { endTurn() }
        do {
            let bench: Bench
            if let id = try await currentID() {
                bench = try await clerk.change(count, ofSeat: "s/1", on: id)
            } else {
                bench = try await clerk.open(guest: guest, count: count)
            }
            server = .ready(bench, stale: nil)
        } catch {
            throw Fault(error)
        }
    }

    func set(_ count: Int, ofSeat seatID: String) async {
        fault = nil
        if let failure = await perform(count == 0 ? .removal(seatID: seatID) : .count(count, seatID: seatID)) {
            fault = failure
        }
    }

    func close() async throws(Fault) {
        await takeTurn()
        defer { endTurn() }
        do {
            guard try await currentID() != nil else {
                throw NoBench()
            }
            server = .ready(nil, stale: nil)
            pending = nil
        } catch {
            throw Fault(error)
        }
    }

    private func currentID() async throws -> String? {
        if case .ready(let bench, _) = server {
            return bench?.id
        }
        let bench = try await clerk.active()
        server = .ready(bench, stale: nil)
        return bench?.id
    }

    private func perform(_ change: Change) async -> Fault? {
        let edit = Edit(id: nextEdit, change: change)
        nextEdit += 1
        if case .count(let count, _) = change {
            requests.append(count)
        }
        edits.append(edit)
        await takeTurn()
        defer {
            endTurn()
            edits.removeAll { waiting in
                waiting.id == edit.id
            }
        }
        guard case .ready(let bench?, _) = server else {
            return nil
        }
        do {
            let updated: Bench
            switch edit.change {
            case .count(let count, let seatID):
                updated = try await clerk.change(count, ofSeat: seatID, on: bench.id)
            case .removal(let seatID):
                updated = try await clerk.change(0, ofSeat: seatID, on: bench.id)
            }
            server = .ready(updated, stale: nil)
            commits.append(edit.id)
            totals.append(updated.seats.first?.count ?? 0)
            return nil
        } catch {
            return Fault(error)
        }
    }

    private func applying(to bench: Bench?) -> Bench? {
        guard var edited = bench else {
            return nil
        }
        for edit in edits {
            switch edit.change {
            case .count(let count, let seatID):
                edited = edited.setting(count, ofSeat: seatID)
            case .removal(let seatID):
                edited = edited.removing(seatID)
            }
        }
        return edited
    }

    private func takeTurn() async {
        if !isBusy {
            isBusy = true
            return
        }
        await withCheckedContinuation { continuation in
            turns.append(continuation)
        }
    }

    private func endTurn() {
        if turns.isEmpty {
            isBusy = false
            return
        }
        let next = turns.removeFirst()
        next.resume()
    }
}

extension Hall {
    static func name(ofGuest path: String) -> String {
        String(path.split(separator: "/").last ?? Substring(path))
    }

    func seat(of guest: String) -> Bench.Seat? {
        guard case .ready(let bench?, _) = state else {
            return nil
        }
        return bench.seats.first { seat in
            guard let path = seat.guest else {
                return false
            }
            return Self.name(ofGuest: path) == guest
        }
    }

    var names: Set<String> {
        var names: Set<String> = []
        guard case .ready(let bench?, _) = server else {
            return names
        }
        for seat in bench.seats {
            if let guest = seat.guest {
                names.insert(guest)
            }
        }
        return names
    }

    func latest(_ benchID: String, clears: Bool = false) async -> Bench? {
        await takeTurn()
        defer { endTurn() }
        guard let current = try? await clerk.active() else {
            return nil
        }
        if current.isClosed {
            server = .ready(nil, stale: nil)
        } else if case .ready(let active?, _) = server, active.id == benchID {
            if !current.seats.isEmpty {
                server = .ready(current, stale: nil)
            } else if clears {
                server = .ready(nil, stale: nil)
            }
        }
        return current
    }
}
