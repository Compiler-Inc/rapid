let fills: [Fill] = [.level(0), .level(1), .empty, .full]
for a in fills { print(fills.map { same(a, $0) }) }
let notes: [Note] = [.text("a"), .text(""), .none, .hidden, .lost]
for a in notes { print(notes.map { a == $0 }) }
let wires: [Wire] = [.number(0), .number(1), .name("a"), .name("b"), .start, .stop, .pause]
for a in wires { print(wires.map { other(a, $0) }) }
print(Set(wires + wires).count, wires.firstIndex(of: .pause) ?? -1)
