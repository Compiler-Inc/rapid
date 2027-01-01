struct Reel: ~Copyable {
    var length: Int

    init(length: Int) {
        self.length = length
        print("wind \(length)")
    }

    deinit {
        print("cut \(length)")
    }

    func show() {
        print("reel of \(length)")
    }
}

func scrap(_ reel: consuming Reel) {
    print("scrap \(reel.length)")
}

func compare(_ kept: borrowing Reel, _ given: consuming Reel) {
    print("compare \(kept.length) with \(given.length)")
}

func twice(_ body: () -> Void) {
    body()
    body()
    print("called twice")
}

struct Rack: ~Copyable {
    var left: Reel
    var right: Reel
    var spare: Int
}

struct Holder<Content: ~Copyable>: ~Copyable {
    var content: Content
}

final class Shelf<Item: ~Copyable> {
    var item: Item

    init(_ item: consuming Item) {
        self.item = item
    }
}
