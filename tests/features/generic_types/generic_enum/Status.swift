func statusText(_ state: Loading<String>) -> String {
    switch state {
    case .idle:
        return "idle"
    case .running(let percent):
        return "at \(percent)"
    case .done(let text, let attempts):
        return "got \(text) after \(attempts)"
    case .failed(let reason):
        return "failed: \(reason)"
    }
}

func measured(_ state: Loading<String>) -> Loading<Int> {
    return state.mapped { $0.count }
}

func insert(_ value: Int, into tree: Tree<Int>) -> Tree<Int> {
    guard case .node(let left, let current, let right) = tree else {
        return .node(.leaf, value, .leaf)
    }
    if value < current {
        return .node(insert(value, into: left), current, right)
    }
    return .node(left, current, insert(value, into: right))
}
