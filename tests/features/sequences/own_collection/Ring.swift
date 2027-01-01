struct Ring: Collection {
    private var storage: [String]
    private var head: Int

    init(_ storage: [String], head: Int) {
        self.storage = storage
        self.head = head
    }

    var startIndex: Int { 0 }
    var endIndex: Int { storage.count }

    func index(after i: Int) -> Int {
        return i + 1
    }

    subscript(position: Int) -> String {
        return storage[(head + position) % storage.count]
    }

    mutating func rotate(by n: Int) {
        head = (head + n) % storage.count
    }
}
