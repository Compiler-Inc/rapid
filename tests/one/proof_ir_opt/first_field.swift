// Reading a trivial field must preserve the owner's lifetime, the nil
// branch, and the ordering of subsequent mutations.
final class Label {
    let name: String
    init(_ name: String) { self.name = name }
}

struct Record {
    var number: Int
    var label: Label
    var samples: [Int]
}

@inline(never)
func leading(_ entries: inout [Record]) -> Int {
    guard let first = entries.first else { return -1 }
    return first.number
}

@inline(never)
func collect(_ entries: inout [Record], _ n: Int) -> Int {
    var total = 0
    for _ in 0..<n {
        total += entries.first!.number
        entries[0].number += 1
    }
    return total
}

@inline(never)
func takeLabel(_ entries: inout [Record]) -> Label {
    let label = entries.first!.label
    entries.removeAll()
    return label
}

var entries: [Record] = []
precondition(leading(&entries) == -1)
let marker = Label("first")
entries.append(Record(number: 12, label: marker, samples: [2, 4, 6]))
entries.append(Record(number: -4, label: Label("next"), samples: []))
let old = entries
precondition(leading(&entries) == 12)
precondition(collect(&entries, 10) == 165)
precondition(old[0].number == 12 && leading(&entries) == 22)
precondition(entries[0].samples == [2, 4, 6])
precondition(takeLabel(&entries) === marker)
precondition(leading(&entries) == -1)
