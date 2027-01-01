private struct Key: Equatable {
    let value: Int
}

private func == (lhs: Key, rhs: Key) -> Bool {
    lhs.value % 2 == rhs.value % 2
}

enum Task {
    fileprivate enum Phase: Int, Comparable {
        case first, second
    }
}

private func < (lhs: Task.Phase, rhs: Task.Phase) -> Bool {
    lhs.rawValue > rhs.rawValue
}

private func == (lhs: Task.Phase, rhs: Task.Phase) -> Bool {
    lhs.rawValue == rhs.rawValue
}

func equal<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func before<T: Comparable>(_ a: T, _ b: T) -> Bool { a < b }

print(equal(Key(value: 1), Key(value: 3)), before(Task.Phase.first, .second))
