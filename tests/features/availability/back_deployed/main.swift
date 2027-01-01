import Foundation

let a = Date(timeIntervalSince1970: 1), b = Date(timeIntervalSince1970: 2)
let span = Span(start: a, end: b)
print(span.holds(a), span.holds(b), span.holds(b.addingTimeInterval(1)), span.isEmpty(), Span(start: b, end: b).isEmpty())
print(latest([a, b, a], not: a) == a, latest([b, a, b], not: b) == b, latest([b], not: a) == nil)
print(order(a, b), order(b, a), order(a, a))
