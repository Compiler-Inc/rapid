import Foundation

nonisolated(unsafe) var log: [String] = []

final class Part {
    let name: String
    init(_ name: String) { self.name = name }
    deinit { log.append(name) }
}

class Entry: NSObject {
    let first: Part
    @objc dynamic var next: Entry?
    let last: Part
    init(_ id: Int, _ next: Entry?) {
        first = Part("first \(id)")
        last = Part("last \(id)")
        self.next = next
    }
    deinit { log.append("entry") }
}

final class Marked: Entry {
    var other: Marked?
    let mark: Part
    init(_ id: Int, _ other: Marked?) {
        self.other = other
        mark = Part("mark \(id)")
        super.init(id, nil)
    }
}

nonisolated(unsafe) var untied = 0

/// A long list of objects that Objective-C counts goes away in the same loop.
final class Knot: NSObject {
    var next: Knot?
    init(_ next: Knot?) { self.next = next }
    deinit { untied += 1 }
}

func rope(_ length: Int) -> Knot? {
    var end: Knot?
    for _ in 0..<length { end = Knot(end) }
    return end
}
