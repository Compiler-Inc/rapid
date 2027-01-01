struct Ring<Element> {
    var items: [Element]
    init(_ items: [Element]) { self.items = items }
}

extension Ring: Collection, MutableCollection {
    typealias Index = Int
    var startIndex: Int { 0 }
    var endIndex: Int { items.count }
    func index(after i: Int) -> Int { i + 1 }
    subscript(position: Int) -> Element {
        get { items[position] }
        set { items[position] = newValue }
    }
    func _copyContents(initializing buffer: UnsafeMutableBufferPointer<Element>) -> (Iterator, UnsafeMutableBufferPointer<Element>.Index) {
        (self.makeIterator(), buffer.startIndex)
    }
}

struct Windowed<Element>: RandomAccessCollection, MutableCollection {
    var items: [Element]
    var startIndex: Int { 0 }
    var endIndex: Int { items.count }
    subscript(index: Int) -> Element {
        get { items[index] }
        set { items[index] = newValue }
    }
    subscript(bounds: Range<Int>) -> SubSequence {
        get { Slice(base: self, bounds: bounds) }
        set {
            var idx = bounds.lowerBound
            var it = newValue.makeIterator()
            while let val = it.next(), idx != bounds.upperBound {
                items[idx] = val
                idx += 1
            }
        }
    }
}

func run() {
    let r = Ring([1, 2, 3])
    var it = r.makeIterator()
    print(it.next() ?? -1, it.next() ?? -1)
    var w = Windowed(items: [10, 20, 30])
    w[0..<2] = Windowed(items: [70, 80])[0..<2]
    print(w.items[0], w.items[1], w.items[2])
}
