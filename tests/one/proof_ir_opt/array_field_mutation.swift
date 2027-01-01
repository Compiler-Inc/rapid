// Bulk edits through a generic stored array keep the original access
// scope and leave other owners of the storage unchanged.
final class Buffer<Element> {
    var elements: [Element]

    init(_ elements: [Element]) { self.elements = elements }

    @inline(never)
    func trim(front: Int, back: Int) {
        elements.removeFirst(front)
        elements.removeLast(back)
    }

    @inline(never)
    func erase(_ bounds: Range<Int>) {
        elements.removeSubrange(bounds)
    }
}

let numbers = Buffer(Array(0..<32))
let before = numbers.elements
numbers.trim(front: 3, back: 5)
precondition(numbers.elements == Array(3..<27))
precondition(before == Array(0..<32))
numbers.trim(front: 0, back: 0)
numbers.erase(1..<1)
let snapshot = numbers.elements
numbers.erase(1..<23)
precondition(numbers.elements == [3, 26] && snapshot == Array(3..<27))
numbers.trim(front: 0, back: 2)
precondition(numbers.elements.isEmpty)

var released = 0
final class Item {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { released += 1 }
}

@inline(never)
func releaseElements() {
    let buffer = Buffer((0..<16).map { Item($0) })
    let shared = buffer.elements
    buffer.trim(front: 2, back: 3)
    precondition(buffer.elements.count == 11 && shared.count == 16)
    precondition(buffer.elements[0] === shared[2])
    buffer.erase(0..<11)
    withExtendedLifetime(shared) { precondition(released == 0) }
}
releaseElements()
precondition(released == 16)
