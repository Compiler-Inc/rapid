func check<T: Hashable>(_ a: T, _ b: T, _ c: T) {
    print(a == b, a.hashValue == b.hashValue, Set([a, b, c]).count)
}

let a = RecordKey(rawValue: Record(id: 7, revision: 1))
let b = RecordKey(rawValue: Record(id: 7, revision: 2))
let c = RecordKey(rawValue: Record(id: 9, revision: 1))
check(a, b, c)

let first = ProjectedKey(rawValue: 7)
var second = first
second.revision += 1
check(first, second, ProjectedKey(rawValue: 9))

check(ComputedKey(rawValue: a.rawValue), ComputedKey(rawValue: b.rawValue), ComputedKey(rawValue: c.rawValue))

let original = ConditionalKey(rawValue: Payload(value: 7))
var updated = original
updated.revision += 1
check(original, updated, ConditionalKey(rawValue: Payload(value: 9)))
