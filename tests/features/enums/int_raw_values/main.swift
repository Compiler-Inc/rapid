print(Priority.low.rawValue, Priority.normal.rawValue, Priority.high.rawValue, Priority.urgent.rawValue)
for number in [-5, 10, 11, 12, 500, 0] {
    let found = Priority(rawValue: number)
    print(number, found == nil, priority(from: number).rawValue)
}
print(outranks(.urgent, .low), outranks(.normal, .high))
for raw: UInt8 in [65, 66, 67, 68, 250, 0] {
    print(grade(for: raw))
}
