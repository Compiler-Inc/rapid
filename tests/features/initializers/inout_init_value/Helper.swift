struct Counter {
    var value: Int
}

struct Snapshot {
    let taken: Int

    init(consuming counter: inout Counter) throws {
        self.taken = counter.value
        counter.value += 1
    }
}

func run() {
    let make: (inout Counter) throws -> Snapshot = Snapshot.init(consuming:)
    var c = Counter(value: 7)
    let s = try! make(&c)
    print(s.taken, c.value)
}
