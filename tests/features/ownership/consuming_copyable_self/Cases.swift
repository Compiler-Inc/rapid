struct Bag<T> {
    var items: [T]
    var start: Int

    struct Iter {
        var base: Bag<T>
        var idx: Int
    }

    __consuming func makeIter() -> Iter {
        Iter(base: self, idx: start)
    }

    __consuming func shifted() -> Bag<T> {
        self.withOffset(self.start)
    }

    __consuming func withOffset(_ n: Int) -> Bag<T> {
        Bag(items: items, start: start + n)
    }

    __consuming func doubled() -> Bag<T> {
        var out = self.withOffset(1)
        out.items.append(contentsOf: self.items)
        return out
    }
}

struct BagSlice: Sequence {
    var values: [Int]
    var offset: Int

    func makeIterator() -> IndexingIterator<[Int]> {
        values.makeIterator()
    }

    __consuming func sumThenShift() -> (Int, Int) {
        var total = 0
        for v in self {
            total += v
        }
        return (total, self.offset + values.count)
    }
}
