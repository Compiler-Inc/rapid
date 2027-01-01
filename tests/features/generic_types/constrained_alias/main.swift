protocol Indexed: Collection where Element == (key: Key, value: Value) {
    associatedtype Key: Hashable
    associatedtype Value
}
extension Dictionary: Indexed {}

struct Cursor<C: Collection> {
    typealias Entry = C.Element
    typealias Saved = [Entry?]
    var first: Entry
    var rest: C
}

extension Cursor where C: Indexed {
    init(_ first: Entry, rest: C) {
        self.first = first
        self.rest = rest
    }
    mutating func replace(_ replacement: Entry) -> C.Key {
        let previous = first.key
        first = replacement
        return previous
    }
    func recalled(_ entries: Saved) -> C.Value? {
        entries.isEmpty ? nil : entries[0]?.value
    }
}

var words = Cursor<[String: Int]>(("a", 7), rest: [:])
print(words.replace(("b", 3)), words.first.value)
print(words.recalled([("c", 4), nil]) ?? 0, words.recalled([nil]) ?? 0)
var keys = Cursor<[Int: String]>((2, "tiny"), rest: [:])
print(keys.replace((3, "large")), keys.first.value)
let plain = Cursor(first: 9, rest: [10, 20])
print(plain.first)
