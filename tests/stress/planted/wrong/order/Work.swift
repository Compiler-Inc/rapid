/// The fault: it takes the order in which two tasks were made for the order in which they run.
actor List {
    var items: [Int] = []
    func add(_ i: Int) { items.append(i) }
}

func work(disturbed: Bool) async -> String {
    var lost = 0
    for _ in 0..<(disturbed ? 200 : 0) {
        let list = List()
        let first = Task.detached { await list.add(1) }
        let second = Task.detached { await list.add(2) }
        await first.value
        await second.value
        if await list.items != [1, 2] { lost += 1 }
    }
    return lost == 0 ? "in order" : "not in order"
}
