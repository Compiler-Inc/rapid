var a = Ticket(), b = Ticket()
print(a == b, a.hashValue == b.hashValue)
b.phase = .on(2)
print(a == b)
b = a
b.log()
print(a == b, Set([a, b, a]).count)
b = a
b.doubled[0] = 7
print(a == b)
var one = Pair(Phase.off)
print(one == Pair(.off))
one.spare = .on(1)
print(one == Pair(.off))
print(Seat.taken(a, by: one) == .taken(a, by: one), Seat.taken(a, by: one) == .taken(a, by: nil), Seat.none == .none)
