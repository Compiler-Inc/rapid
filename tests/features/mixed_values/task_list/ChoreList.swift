struct ChoreList {
    var chores: [Chore]
    var today: Int {
        didSet { history.append(oldValue) }
    }
    private(set) var history: [Int] = []

    init(today: Int, chores: [Chore]) {
        self.today = today
        self.chores = chores
    }

    subscript(id: Int32) -> Chore? {
        get { chores.first { $0.id == id } }
        set {
            guard let index = chores.firstIndex(where: { $0.id == id }) else {
                if let newValue { chores.append(newValue) }
                return
            }
            if let newValue {
                chores[index] = newValue
            } else {
                chores.remove(at: index)
            }
        }
    }

    mutating func finish(_ id: Int32) {
        guard var chore = self[id] else { return }
        chore.isDone = true
        if case .every(let days) = chore.repeats {
            chore.due = (chore.due ?? today) + days
            chore.isDone = false
        }
        self[id] = chore
    }
}

func overdue(_ list: ChoreList) -> [String] {
    return list.chores
        .filter { chore in chore.due.map { $0 < list.today } ?? false }
        .map { $0.title }
}
