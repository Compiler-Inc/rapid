protocol Change {
    func change(_ item: consuming Message) -> Message
}
struct Writer: Change {
    func change(_ item: consuming Message) -> Message {
        item.kind = .second
        item.values.append(6)
        return item
    }
}
let original = Message(kind: .first, values: [3])
let updated = Writer().change(original)
print(original.kind, original.values, updated.kind, updated.values)
