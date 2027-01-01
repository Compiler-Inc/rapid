enum Loading<Value> {
    case idle
    case running(percent: Int)
    case done(Value, attempts: Int8)
    case failed(String)

    var value: Value? {
        if case .done(let value, _) = self {
            return value
        }
        return nil
    }

    func mapped<Other>(_ body: (Value) -> Other) -> Loading<Other> {
        switch self {
        case .idle:
            return .idle
        case .running(let percent):
            return .running(percent: percent)
        case .done(let value, let attempts):
            return .done(body(value), attempts: attempts)
        case .failed(let reason):
            return .failed(reason)
        }
    }
}

indirect enum Tree<Value> {
    case leaf
    case node(Tree<Value>, Value, Tree<Value>)

    var values: [Value] {
        switch self {
        case .leaf:
            return []
        case .node(let left, let value, let right):
            return left.values + [value] + right.values
        }
    }
}
