import Foundation

let long = "a name that is long enough to be an object of its own"
let shelf = Shelf(name: Notification.Name(long))
var entry = Entry(key: .size, count: 1, more: nil, note: Notification.Name("short"))
shelf.put(entry)
entry.more = .nameKey
entry.key = FileAttributeKey(rawValue: long)
entry.count += 1
shelf.put(entry)

print(shelf.entries.map(\.key.rawValue), shelf.entries.map(\.count))
print(shelf.last?.more == .nameKey, shelf.entries[0].more == nil, shelf.name.rawValue.count)
print(text(shelf.source))
shelf.source = .both(.isDirectoryKey, entry)
print(text(shelf.source))
shelf.source = .domain(.timedOut)
print(text(shelf.source))

let copies = twice(entry)
print(copies.count, copies[1].key == entry.key, copies[0].note.rawValue)
let pair = Pair(a: entry, b: Optional(FileAttributeKey.type))
let any: Any = pair
if let back = any as? Pair<Entry, FileAttributeKey?> { print(back.a.key.rawValue.count, back.b == .type) }
shelf.last = nil
shelf.entries.removeAll()
print(shelf.last == nil, shelf.entries.isEmpty, copies[1].key.rawValue.count)
print(MemoryLayout<Entry>.size, MemoryLayout<FileAttributeKey?>.size, MemoryLayout<Source>.size)
