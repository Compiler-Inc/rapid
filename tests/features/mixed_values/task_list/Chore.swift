enum Repeat {
    case never
    case every(days: Int)
}

struct Chore {
    struct Step {
        var title: String
        var done = false
    }

    let id: Int32
    var title: String
    var repeats: Repeat = .never
    var due: Int?
    var steps: [Step] = []

    var progress: Double {
        guard !steps.isEmpty else { return 0 }
        return Double(steps.filter { $0.done }.count) / Double(steps.count)
    }

    var isDone: Bool {
        get { !steps.isEmpty && steps.allSatisfy { $0.done } }
        set {
            for index in steps.indices {
                steps[index].done = newValue
            }
        }
    }
}
