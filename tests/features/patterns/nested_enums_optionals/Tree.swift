enum Load {
    case idle
    case done(Result)
    case failed(code: Int, retry: Bool?)

    enum Result {
        case value(Int?)
        case list([String])
    }
}

func describe(_ load: Load?) -> String {
    switch load {
    case nil:
        return "no load"
    case .idle?:
        return "idle"
    case .done(.value(let number?))?:
        return "value \(number)"
    case .done(.value(nil))?:
        return "empty value"
    case .done(.list(let items))? where items.isEmpty:
        return "empty list"
    case .done(.list(let items))?:
        return "list \(items.count) \(items[0])"
    case .failed(let code, true?)?:
        return "retry \(code)"
    case .failed(let code, false?)?:
        return "gave up \(code)"
    case .failed(let code, nil)?:
        return "failed \(code)"
    }
}
