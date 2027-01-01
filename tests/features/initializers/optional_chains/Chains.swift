struct Measure {
    let text: String?
    let count: Int
    let repeated: Int

    init(_ input: String?) {
        text = input
        count = text?.count ?? -1
        repeated = self.text?.count ?? -2
    }
}

struct Part<T> {
    var value: T
    mutating func replace(_ other: T) { value = other }
}

struct Container<T> {
    var part: Part<T>?
    let original: T?
    let current: T?

    init(_ input: Part<T>?, _ replacement: T) {
        part = input
        original = part?.value
        part?.replace(replacement)
        current = part?.value
    }
}

class Base {
    let size: Int
    init(_ size: Int) { self.size = size }
}

final class Note {
    let text: String?
    var observed = 0
    init(_ text: String?) { self.text = text }
    func record(_ value: Base) { observed += value.size }
}

final class Row: Base {
    let note: Note?
    let first: Int

    init(_ keep: Bool, _ source: Note?) {
        if keep { note = source } else { note = nil }
        first = note?.text?.count ?? -3
        super.init(first)
        note?.record(self)
    }
}

struct Forced {
    let part: Part<Int>?
    let n: Int
    init(_ value: Int) {
        part = Part(value: value)
        n = part!.value
    }
}
