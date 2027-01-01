import Foundation

func report(_ e: any Described) -> String { "\(e.code): \(e.errorDescription ?? "-")" }
func label<T: Tagged>(_ t: T) -> String { "\(t) \(t.tag == t.tag)" }

print(report(Missing(code: 4)), Missing(code: 4) == Missing(code: 4), Missing(code: 4) == Missing(code: 5))
print([Broken.wire, .plug].map(report), Set([Broken.wire, .plug, .wire]).count)
print(label(Labelled(code: 1, tag: "x")), Labelled(code: 1, tag: 2) == Labelled(code: 1, tag: 3))
print(Box(unit: Metre(amount: 2), count: 2) == Box(unit: Metre(amount: 2), count: 3), Metre.symbol)
print(largest([3, 9, 4].map { Box(unit: Ticket(amount: $0), count: $0) }) ?? -1, Ticket(amount: 5).price())
let a = Either<Ticket, Metre>.left(Ticket(amount: 1)), b = Either<Ticket, Metre>.right(Metre(amount: 1))
print(a == a, a == b, b == b, b == .right(Metre(amount: 2)))
