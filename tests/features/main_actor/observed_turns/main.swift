import Observation

@MainActor
func line(_ hall: Hall) -> String {
    let seats: String
    switch hall.state {
    case .waiting: seats = "waiting"
    case .broken(let fault): seats = "broken \(fault.text)"
    case .ready(let bench, let stale):
        let list = bench.map { b in b.seats.map { "\($0.id)x\($0.count)" } }
        seats = "\(list ?? ["none"]) \(stale?.text ?? "fresh")"
    }
    return "\(seats) guests \(hall.guests) busy \(hall.isBusy) fault \(hall.fault?.text ?? "-") pending \(hall.pending?.note ?? "-")"
}

let scope = Scope()
let hall = scope.hall
print(hall === scope.hall, scope.made)
print(line(hall))
do {
    try await hall.close()
} catch {
    print("close:", error.text)
}
hall.pending = Pending(benchID: "b1", note: "soon")
do {
    try await hall.add("ann", count: -1)
} catch {
    print("add:", error.text)
}
withObservationTracking {
    print("seen", hall.guests)
} onChange: {
    print("changed")
}
try await hall.add("ann", count: 3)
print(line(hall))
print(hall.names, hall.seat(of: "ann")?.count ?? 0, hall.seat(of: "bob") == nil)

async let first: Void = hall.set(5, ofSeat: "s/1")
async let second: Void = hall.set(7, ofSeat: "s/1")
async let third: Void = hall.set(2, ofSeat: "s/9")
_ = await (first, second, third)
// Children can enter in any order. The queue must serve each edit exactly once,
// in arrival order, and changing the absent seat must leave the count alone.
precondition(hall.requests.sorted() == [2, 5, 7])
precondition(hall.commits == [0, 1, 2])
var total = 3
var snapshots: [Int] = []
for count in hall.requests {
    if count != 2 { total = count }
    snapshots.append(total)
}
precondition(hall.totals == snapshots)
precondition(hall.guests == total && hall.seat(of: "ann")?.count == total)
precondition(hall.drained && !hall.isBusy && hall.fault == nil)
await hall.set(7, ofSeat: "s/1")
print(line(hall))
await hall.set(0, ofSeat: "s/1")
print(line(hall))
print(await hall.latest("b1", clears: true)?.id ?? "none")
print(line(hall))
if (try? await hall.close()) == nil {
    print("nothing to close")
}
try await hall.add("bob", count: 1)
try await hall.close()
print(line(hall))
