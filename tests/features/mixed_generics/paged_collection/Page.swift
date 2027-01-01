struct Page<Element> {
    let number: Int
    let elements: [Element]
}

extension Page: Equatable where Element: Equatable {}
extension Page: Hashable where Element: Hashable {}

extension Page: Sequence {
    func makeIterator() -> IndexingIterator<[Element]> {
        return elements.makeIterator()
    }
}

struct Paged<Base: Collection>: Sequence, IteratorProtocol {
    private let base: Base
    private let size: Int
    private var position: Base.Index
    private var number = 1

    init(_ base: Base, size: Int) {
        self.base = base
        self.size = size
        self.position = base.startIndex
    }

    mutating func next() -> Page<Base.Element>? {
        guard position != base.endIndex else {
            return nil
        }
        let end = base.index(position, offsetBy: size, limitedBy: base.endIndex) ?? base.endIndex
        let page = Page(number: number, elements: Array(base[position..<end]))
        position = end
        number += 1
        return page
    }
}

extension Collection {
    func paged(by size: Int) -> Paged<Self> {
        return Paged(self, size: size)
    }
}
