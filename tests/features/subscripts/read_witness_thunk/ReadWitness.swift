struct ByteItem: Equatable {
    let raw: Int8
}

struct ReadCollection: Collection {
    var items: [ByteItem]
    typealias Element = ByteItem
    typealias Index = Int

    var startIndex: Int { items.startIndex }
    var endIndex: Int { items.endIndex }

    func index(after i: Int) -> Int { i + 1 }

    subscript(position: Int) -> ByteItem {
        _read {
            yield items[position]
        }
    }
}

func sumViaProtocol<C: Collection>(_ c: C) -> Int where C.Element == ByteItem {
    var total = 0
    for item in c {
        total += Int(item.raw)
    }
    return total
}
