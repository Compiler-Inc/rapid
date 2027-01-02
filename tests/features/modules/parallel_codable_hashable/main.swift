let a = Envelope(header: Header(id: 1, name: "one", flags: FlagSet(raw: 3)),
                 payload: .label("x", FlagSet(raw: 5)), tags: [.alpha, .gamma])
let b = Envelope(header: Header(id: 1, name: "one", flags: FlagSet(raw: 3)),
                 payload: .label("x", FlagSet(raw: 5)), tags: [.alpha, .gamma])
let c = Envelope(header: Header(id: 2, name: "two", flags: FlagSet(raw: 0)),
                 payload: .count(9), tags: [.beta])
print("rt:", roundTrip(a), roundTrip(c))
print("eq:", a == b, a == c)
print("set:", uniqueCount([a, b, c]))
