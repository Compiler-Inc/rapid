var events: [Int] = []
var cutoff = 4

@inline(never)
func accept(_ value: Int) -> Bool {
    events.append(value)
    return value < cutoff
}

@inline(never)
func record(_ n: Int) -> [[Int]] {
    let collection = AnyCollection(1..<n)
    let erased = AnySequence((1..<n).makeIterator())
    var results: [[Int]] = []
    events = []
    for x in collection.prefix(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    events = []
    for x in erased.prefix(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    events = []
    for x in collection.lazy.prefix(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    events = []
    for x in erased.lazy.prefix(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    events = []
    for x in collection.drop(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    events = []
    for x in erased.drop(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    events = []
    for x in collection.lazy.drop(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    events = []
    for x in erased.lazy.drop(while: { accept($0) }) { events.append(-x) }
    results.append(events)
    return results
}

@inline(never)
func require(_ condition: Bool) { precondition(condition) }

for trace in record(1) { require(trace.isEmpty) }
let full = record(8)
for i in 0..<2 {
    require(full[i] == [1, 2, 3, 4, -1, -2, -3])
    require(full[i + 2] == [1, -1, 2, -2, 3, -3, 4])
}
for i in 4..<8 { require(full[i] == [1, 2, 3, 4, -4, -5, -6, -7]) }
cutoff = 1
let none = record(5)
for i in 0..<4 { require(none[i] == [1]) }
for i in 4..<8 { require(none[i] == [1, -1, -2, -3, -4]) }
cutoff = 10
let all = record(4)
for i in 0..<2 {
    require(all[i] == [1, 2, 3, -1, -2, -3])
    require(all[i + 2] == [1, -1, 2, -2, 3, -3])
}
for i in 4..<8 { require(all[i] == [1, 2, 3]) }

events = []
for x in AnySequence(1..<10).lazy.prefix(while: { accept($0) }) {
    events.append(-x)
    if x == 2 { break }
}
require(events == [1, -1, 2, -2])
